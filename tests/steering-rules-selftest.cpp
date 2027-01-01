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
// rides, each with its own case. What a walk's rule asks of a way and a creature (AS18a, AT62, AU1): which creatures
// are on the way, the attack on a wanted one, the end an order walks to, and the entries of a way under the layer.
// Jumps (jump-movement JM13): every old step again with jumps on offer that never land, hand cases in a world with
// heights, each also mirrored and turned, and generated worlds with slabs, where the test computes on its own what a
// jump is worth. `jumps` runs these alone, `jumps <first> <count>` more worlds, `jump-mutants` the wrong rules of the
// jumps, `trace jump-hop:<seed>` one world.
// Water (water-movement WM10b): the rule in space, by hand cases over a bed, blocks and a ceiling, then in generated
// worlds with a shore, played through both rules, where the test measures each entry on its own. `water` runs these
// alone, `water <first> <count>` more worlds, `water-mutants` the wrong rules there, `trace water:<seed>` and
// `trace water-flee:<seed>` one world.

#define STEERING_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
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
constexpr int INVARIANTS = 75;
constexpr float EPS = 1e-3f;
// A fleeing bot (AS27a)
constexpr std::uint32_t FLEE_SEED = 20261213;
constexpr int FLEE_WORLDS = 160;
constexpr int FLEE_MUTANT_WORLDS = 60;
constexpr int FLEE_STEPS = 60;
constexpr float FLEE_SECONDS = 1.0f;      // how far ahead a fleeing bot judges the fresh creatures (AS.41)
constexpr float FLEE_REACH_YARDS = 5.0f;  // a melee chaser's strike reach
constexpr float CLIP_YARDS = 1.0f;        // invariant 16: a pass at most this deep into melee creatures is a clip
constexpr float ENTERED_YARDS = 0.01f;    // invariants 14 and 16: deeper than this is entered
// Invariant 19: the decisions of the hand-made cases and the search at bf74acc9, before AS27a (none of them flees);
// renewed at AT60, whose rule 1 drops the disc of a creature that fights someone else or runs home (0x87badffee98cb64f
// before it), and at the reach that waits for no enemy that does not come (invariant 60; 0x9740c7259145deac before it),
// and at the bot that stands instead of going to and fro (AZ15; 0xa0bdc814c67bdbdc before it)
constexpr std::uint64_t NON_FLEEING_FINGERPRINT = 0x6be9129a637ced0eull;
// ... and at aed6d26fd, before the jumps (JM13c): those of a fleeing bot, and those with a way or a kept heading
constexpr std::uint64_t FLEEING_FINGERPRINT = 0x27ab6462a6562fdaull;
constexpr std::uint64_t HEADING_FINGERPRINT = 0xdf377f9fd17cde60ull;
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
constexpr float WALK_EPS = 0.05f;  // the truth's margin: a case nearer a boundary than this is not judged
// Invariant 39 (AT7, AT.8): each search and flee world played again with a carry of a few steps in its first half
constexpr int CARRIED_WORLDS = 400;
constexpr std::uint32_t COMMIT_PLAY_MS = 800;
constexpr int COMMIT_MUTANT_WORLDS = 60;
constexpr int COMMIT_WOBBLES = 3;    // invariant 4: how many alternations a commitment's reasons excuse in one world
constexpr float COMMIT_EPS = 0.05f;  // invariant 65: a case nearer a circle than this is not judged
constexpr int WAY_WORLDS = 120;      // the search's worlds with a way under the walk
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

// The invariant each one's own hand-made case proves; its checks are counted apart. No case: 12, §12's one movement,
// was checked live (AS5d; its case `lapse` is cut); 26 to 31, 40 to 45, 47, 51 to 54 and 56 were the walk's old choice,
// gone with AV4c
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
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "walk-source",
                                                           "recover-near",
                                                           "threat-band",
                                                           "threat-sight",
                                                           "threat-floor",
                                                           "threat-order",
                                                           "sight-memory",
                                                           "carried",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "busy",
                                                           "",
                                                           "chosen-open",
                                                           "chosen-keep",
                                                           "chosen-one",
                                                           "",
                                                           "",
                                                           "",
                                                           "",
                                                           "order-end",
                                                           "",
                                                           "walk-goal",
                                                           "close-way",
                                                           "stand-ranks",
                                                           "comes-now",
                                                           "ground-again",
                                                           "way-far",
                                                           "way-gap",
                                                           "way-corner",
                                                           "commitment",
                                                           "chased-late",
                                                           "jump-gap",
                                                           "jump-gap",
                                                           "jump-detour",
                                                           "jump-pit",
                                                           "jump-ring",
                                                           "water-band",
                                                           "water-rise",
                                                           "water-pier",
                                                           "shore"};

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
std::uint32_t playSeed = SEED;   // the first world of the searches; `seeds` moves it
std::uint32_t playCommitMs = 0;  // how long a played bot keeps a heading (AV.13); 0: the rule without it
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
constexpr std::uint64_t FNV_START = 14695981039346656037ull;
std::uint64_t fingerprint = FNV_START;
std::uint64_t fleeingFingerprint = FNV_START;
std::uint64_t headingFingerprint = FNV_START;
long arcsOffered = 0;  // the arcs asked, none of which landed, while the old worlds were played with jumps on offer
bool fingerprinting = false;
bool fingerprintingRest = false;  // the steps `fingerprinting` leaves out: a fleeing bot's, a way's, a kept heading's

void Fold(std::uint64_t& into, std::uint64_t value)
{
    into ^= value;
    into *= 1099511628211ull;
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
// creature that would not attack never has attention. What a walk asks (AS18a): 23 a creature is on the way exactly
// when its keep-out touches the way now or, moving straight on, within the horizon; 24 the walk's entries drop the
// keep-out of the order's target; 25 only a judgement that is a take is one, unknown is not; 32 the attention of a held
// walk is that of the bot walking the rest of its way, not of the layer's move round. Recovery's (AS15, AS.56): 33 a
// creature is near exactly when it would attack and its keep-out disc covers the standing bot now or within the
// horizon, the 30 yd circle alone making none near; every creature near has attention. Who is a threat (AT1a, AT.5),
// over worlds with floors over each other and walls: 34 a creature that does not fight the bot and is outside the
// engine's height band, or out of sight for SIGHT_LAPSE_SECONDS, has no keep-out, no attention, is not near and is on
// no way, and one that fights the bot keeps what it had; 35 one the engine could let start on the bot (inside its band
// and in sight, or out of sight for less than the lapse) keeps its keep-out, and where the bot stands in its reach that
// keep-out covers the bot, gives attention and is near, the band measured where the bot stands or its way runs within
// the keep-out's radius (HeightToWay, AT2a3); 36 with one floor and no wall every answer is the one the new inputs'
// defaults give, and those answer as before AT1a; 37 no answer depends on the units' order. The near fill's sight
// (AT1b): 38 a unit whose sight matters (SightMatters) and that it does not ask of the engine (SightDecides) gains or
// loses no attention and no nearness by its sight, and one it asks has either in sight; an unknown sight counts the
// unit, a sight lost lapses SIGHT_LAPSE_SECONDS after the last one seen, one never seen at once, and no older answer
// replaces a newer. A close within (VP14a):
// 58 the bot comes to rest inside its range wherever the ground leads straight there, and its own way leaves no rank
// above it worse off
// The stand's rows (positioning VP14a): 59 beside each row they can meet, the upper one's decision wins
// 60 a reach waits only for an enemy that comes to the bot now
// Jumps (jump-movement JM13): 67 with jumps on offer a decision is the one without them, on the same ground, or a jump;
// 68 a jump goes over a direction the ground cut in this step, and only where jumps are offered; 69 it is worth it; 70
// it lands on floor that leads on, within the damage limit and the horizon; 71 no hopping back and forth, of a flight
// in its corner neither
// Water (water-movement WM10b): the invariants above hold there too, as INTERFACE.md §12 words them; 72 height counts:
// every break the rule compares is the one in the entry's span and band, on a track that never passes the ceiling; 73
// every order leads somewhere; 74 in a world that stands still the deciding rule changes at most once, and the land
// rule is handed no direction it does not know AV6a: for 14, 16 and 18 a heading whose ground ends within the second is
// no way out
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

// A turned box over the base floor, higher or lower than it; the last one that holds a place has it
struct Slab
{
    Point at;
    float halfX = 0.0f;
    float halfY = 0.0f;
    float angle = 0.0f;
    float top = 0.0f;
    std::uint8_t floor = 0;  // which floors a walk leads to from it (MAIN_FLOOR, GOAL_FLOOR)
};

constexpr float WALK_STEP_YARDS = 1.07f;  // the ground stops where the height changes by more

// A plane with units, walls and pockets; the fake ground answers from it
struct World
{
    explicit World(std::uint32_t seed) : rng(seed) {}

    Generator rng;
    Bot bot;
    std::vector<Body> bodies;
    std::vector<Wall> walls;
    std::vector<Slab> slabs;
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

Slab const* SlabAt(World const& world, Point at)
{
    for (std::size_t i = world.slabs.size(); i-- > 0;)
    {
        Slab const& slab = world.slabs[i];
        Point const from = Sub(at, slab.at);
        Point const along{std::cos(slab.angle), std::sin(slab.angle)};
        if (std::fabs(Dot(from, along)) <= slab.halfX && std::fabs(Cross(along, from)) <= slab.halfY)
            return &slab;
    }
    return nullptr;
}

float HeightAt(World const& world, Point at)
{
    Slab const* const slab = SlabAt(world, at);
    return slab ? slab->top : 0.0f;
}

// The base floor leads everywhere
std::uint8_t FloorAt(World const& world, Point at)
{
    Slab const* const slab = SlabAt(world, at);
    return slab ? slab->floor : 0xFF;
}

// The yards along the ray to where the height changes by more than a walk's step, by samples; `yards` if nowhere
float SideAhead(World const& world, Point from, Point dir, float yards)
{
    constexpr float SAMPLE = 0.05f;
    float height = HeightAt(world, from);
    for (float at = SAMPLE; at < yards + SAMPLE; at += SAMPLE)
    {
        float const next = HeightAt(world, Add(from, Scale(dir, at)));
        if (std::fabs(next - height) > WALK_STEP_YARDS)
            return at;
        height = next;
    }
    return std::numeric_limits<float>::max();
}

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
    if (!world.slabs.empty())
        reach = std::min(reach, SideAhead(world, from, dir, yards + CLEARANCE_YARDS) - CLEARANCE_YARDS);
    reach = std::max(0.0f, reach);
    Point const end = Add(from, Scale(dir, reach));
    answer.status = Ground::Floor;
    answer.reached = reach;
    answer.endX = end.x;
    answer.endY = end.y;
    answer.endZ = world.slabs.empty() ? 0.05f * end.x : HeightAt(world, end);
    return answer;
}

bool Walkable(World const& world, Point from, std::size_t candidate, float yards)
{
    return candidate == STANDING || Passes(GroundOf(world, from, DirectionAngle(candidate), yards), yards);
}

// The directions the decision under check had refused by its ground; invariant 2 compares it with the candidates the
// ground left it (a candidate it never asked stays one, since the ground is asked lazily in order of preference)
DirectionSet refusedNow;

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

    template <typename P>
    bool Step(OutputAt<P> const& out, std::uint32_t now)
    {
        if (out.report.state == State::Inactive)
        {
            *this = ProgressOracle{};
            return false;
        }
        PreparedAt<P> const& p = out.prepared;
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

// Invariant 4 over runs of one heading: a kept heading lasts longer than a step, so three steps in a row never show the
// bot that goes A.., B.., A.. for ever. Two turns count that neither the ground nor a rank that can be kept forced
constexpr int SWING_RETURNS = 6;  // a world with so many swings
struct Turned
{
    int from = -1;
    int to = -1;
    Point3 at;
};
struct Swings
{
    int heading = -1;
    std::array<int, 2> headings{{-2, -2}};
    bool forced = false;  // the last turn
    int returns = 0;
    std::vector<Turned> turned;  // since the bot last stood
    bool rested = false;         // the last step
    Point3 restsAt;

    // Whether the bot has cause to stand for its swings: it stood for them here, or it has made a turn twice at one
    // place, or it is where it made a turn away from the heading it has
    bool ToAndFro(Point3 const& at) const
    {
        auto const near = [](Point3 const& a, Point3 const& b) { return Length(Sub(a, b)) <= HOLD_YARDS + EPS; };
        if (rested || turned.empty())
            return rested && near(at, restsAt);
        for (std::size_t i = 0; i + 1 < turned.size(); ++i)
        {
            if (turned[i].from == turned.back().to && near(turned[i].at, at))
                return true;
            for (std::size_t j = i + 1; j < turned.size(); ++j)
                if (turned[i].from == turned[j].from && turned[i].to == turned[j].to &&
                    near(turned[i].at, turned[j].at))
                    return true;
        }
        return false;
    }

    // What the bot did from `at`: `rests`, the rule had it stand for its swings
    void Note(int value, int directions, Point3 const& at, bool rests)
    {
        bool const moves = value >= 0 && value < directions;
        rested = rests;
        restsAt = at;
        if (!moves)
            turned.clear();
        else if (heading >= 0 && heading != value)
            turned.push_back({heading, value, at});
        heading = moves ? value : -1;
    }

    // One step's move, and whether its turn, if it is one, was forced. True: the world swings with this step
    bool Add(int value, bool forcedNow, int directions)
    {
        auto const moves = [directions](int move) { return move >= 0 && move < directions; };
        if (value == headings[1])
            return false;
        forcedNow = forcedNow && moves(headings[1]);
        bool const back = headings[0] == value && moves(value) && moves(headings[1]) && !forced && !forcedNow;
        headings = {headings[1], value};
        forced = forcedNow;
        returns += back;
        return back && returns == SWING_RETURNS;
    }
};
long swingingWorlds = 0;
bool printSwings = false;

void CountSwing(Swings const& swings)
{
    ++swingingWorlds;
    if (printSwings)
        std::printf("swings: %u, %d <-> %d\n", currentSeed, swings.headings[0], swings.headings[1]);
}

struct Run
{
    List list;
    Memory memory;
    std::array<Unit, UNITS_MAX + 8> units{};
    std::uint32_t now = 1000;
    ProgressOracle oracle;
    std::array<int, 2> previous{{-2, -2}};
    DirectionSet previousRefused;    // the directions the last step's ground refused
    bool previousForcedOff = false;  // the last step's last direction would break a rank that can be kept
    bool previousInside = false;     // the last step: every option broke some rank
    bool insideWobbled = false;      // this stay inside has had its one exempt wobble (AS.23)
    std::uint32_t headedAt = 0;      // invariant 65: the start, or the last turn of more than 30 degrees
    bool endedBefore = false;        // ... whether the world ended the last step's commitment
    int reasoned = 0;                // invariant 4: the alternations a commitment's reasons excused so far
    Swings swings;
    int turnFrom = -1;  // invariant 18: the held direction of the last turn of more than 90 degrees
    int turnLeft = 0;   // the steps left in which coming back counts as its return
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

template <typename P>
bool SameOutput(OutputAt<P> const& a, OutputAt<P> const& b)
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
// where none does; of these without the ones it found to end `soon`, unless it found that of all (AV6a)
DirectionSet FilterSet(Prepared const& p, DirectionSet const& refused, DirectionSet const& soon)
{
    DirectionSet open;
    DirectionSet gaining;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (!refused.Has(c))
        {
            open.Add(c);
            if (GainsOn(p, c))
                gaining.Add(c);
        }
    DirectionSet const set = gaining.Any() ? gaining : open;
    DirectionSet const lasting = set.Without(soon);
    return lasting.Any() ? lasting : set;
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

using OptionBreaks = std::array<std::array<float, RANKS_MAX>, OPTIONS>;
using OptionFlags = std::array<bool, OPTIONS>;

// Invariants 2 and 3 over every option's breaks at the ranks, highest first; sets what invariant 4 asks of them
// Whether standing is as the hold has it for a bot that goes to and fro: at a rank every option breaks at most
// HOLD_YARDS worse than the best, but nothing more at a rank with a keep-out
template <typename P>
bool MayRest(OptionFlags const& walkable, OptionBreaks const& breaks, std::uint8_t const* ranks, std::size_t rankCount,
             std::array<bool, RANKS_MAX> const& keepOuts)
{
    OptionFlags equal = walkable;
    OptionFlags rivals = walkable;
    for (std::size_t i = 0; i < rankCount; ++i)
    {
        std::size_t const r = ranks[i];
        float const standing = breaks[STANDING_OPTION][r];
        float best = std::numeric_limits<float>::max();
        float rival = IN_SPACE<P> ? standing : best;
        for (Option o = 0; o < OPTIONS; ++o)
        {
            best = equal[o] ? std::min(best, breaks[o][r]) : best;
            rival = rivals[o] ? std::min(rival, breaks[o][r]) : rival;
        }
        bool const yard = best > KEPT_YARDS && !keepOuts[r];
        if (standing > (yard ? rival + HOLD_YARDS : best + Tolerance(best)) + EPS)
            return false;
        for (Option o = 0; o < OPTIONS; ++o)
        {
            equal[o] = equal[o] && breaks[o][r] <= best + Tolerance(best);
            rivals[o] = rivals[o] && breaks[o][r] <= rival + Tolerance(rival);
        }
    }
    return true;
}

template <typename P>
void CheckOrder(OutputAt<P> const& out, OptionFlags const& walkable, OptionBreaks const& breaks,
                std::uint8_t const* ranks, std::size_t rankCount, std::size_t last)
{
    std::array<bool, RANKS_MAX> keepOuts{};
    for (std::size_t e = 0; e < out.prepared.entryCount; ++e)
        if (out.prepared.measured[e] && out.prepared.entries[e].kind == Kind::FartherThan)
            keepOuts[out.prepared.entries[e].rank] = true;
    for (std::size_t i = 0; i < rankCount; ++i)
    {
        float least = std::numeric_limits<float>::max();
        for (Option o = 0; o < OPTIONS; ++o)
            if (walkable[o])
                least = std::min(least, breaks[o][ranks[i]]);
        insideNow = insideNow || least > KEPT_YARDS;
    }
    std::size_t const d = out.decision.move == Move::Go ? out.decision.candidate : STANDING;
    // Rank by rank from the highest: some option of the decision is within the tolerance of the best walkable option
    // among those equal to the best (within the tolerance) at every higher rank. So when a walkable option keeps a
    // rank, the decision keeps it by one of its stops, and no lower rank buys more of a higher one's break.
    // The held last direction (§6.5, AS.22) may instead be up to HOLD_YARDS worse at a rank the best breaks anyway:
    // than the best of those equal so far, on land; in water the best of itself and those it has not beaten.
    OptionFlags equal = walkable;
    OptionFlags held = walkable;    // read for the last direction's options only
    OptionFlags rivals = walkable;  // what those are held against
    bool ordered = true;
    for (std::size_t i = 0; i < rankCount; ++i)
    {
        std::size_t const r = ranks[i];
        float best = std::numeric_limits<float>::max();
        for (Option o = 0; o < OPTIONS; ++o)
            if (equal[o])
                best = std::min(best, breaks[o][r]);
        float const limit = best + Tolerance(best);
        float bestRival = std::numeric_limits<float>::max();
        for (Option o = 0; o < OPTIONS; ++o)
            if (rivals[o] || (IN_SPACE<P> && CandidateOf(o) == last && held[o]))
                bestRival = std::min(bestRival, breaks[o][r]);
        float const holdLimit = best > KEPT_YARDS ? bestRival + HOLD_YARDS : limit;
        bool lastBefore = false;
        bool lastAfter = false;
        for (Option o = 0; o < OPTIONS; ++o)
        {
            equal[o] = equal[o] && breaks[o][r] <= limit;
            rivals[o] = rivals[o] && breaks[o][r] <= bestRival + Tolerance(bestRival);
            if (CandidateOf(o) == last)
            {
                lastBefore = lastBefore || held[o];
                held[o] = held[o] && breaks[o][r] <= holdLimit;
                lastAfter = lastAfter || held[o];
            }
        }
        lastForcedOff = lastForcedOff || (best <= KEPT_YARDS && lastBefore && !lastAfter);
        bool left = false;
        for (Option o = 0; o < OPTIONS; ++o)
            left = left || ((equal[o] || (d == last && held[o])) && CandidateOf(o) == d);
        if (ordered && !left && !tally.quiet && !out.committed && !out.rests)
        {
            std::printf("  rank %zu: decision %zu has no option within %.4f of the best;", r, d,
                        best + Tolerance(best));
            for (std::size_t s = 0; s < (d == STANDING ? 1 : STOPS); ++s)
                std::printf(" s%zu=%.4f", s + 1, breaks[OptionOf(d, s)][r]);
            std::printf(" | refused %u tests %u\n", out.refused, out.groundTests);
        }
        ordered = ordered && left;
    }
    Check(2, ordered || out.committed || (out.rests && MayRest<P>(walkable, breaks, ranks, rankCount, keepOuts)),
          "a lower rank bought a break of a higher one");
    bool standingKeeps = true;
    for (std::size_t i = 0; i < rankCount; ++i)
        standingKeeps = standingKeeps && breaks[STANDING_OPTION][ranks[i]] <= KEPT_YARDS;
    if (standingKeeps && !out.prepared.flees)
        Check(3, out.decision.move == Move::Stand, "standing keeps every entry and the bot moves");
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
    OptionFlags walkable{};
    OptionBreaks breaks{};
    bool same = true;
    DirectionSet const filtered = p.flees ? FilterSet(p, refusedNow, out.endsSoon) : DirectionSet{};
    for (std::size_t c = 0; c < CANDIDATES; ++c)
    {
        if (c != STANDING && c >= p.candidates)
            continue;
        bool const open = c == STANDING ? !p.flees : p.canMove && !refusedNow.Has(c) && (!p.flees || filtered.Has(c));
        // The ground's truth: a refusal the fake ground would not give is a fault of the decision
        if (c != STANDING && refusedNow.Has(c))
            Check(2, !Walkable(world, from, c, p.yards), "a walkable direction was refused");
        if (c != STANDING && out.endsSoon.Has(c))
            Check(2, p.flees && !Walkable(world, from, c, p.bot.speed * FLEE_SECONDS),
                  "a direction with ground for a second was left out");
        for (std::size_t i = 0; i < p.rankCount; ++i)
        {
            std::size_t const r = p.ranks[i];
            std::array<float, STOPS> atOnce{};
            StopBreaks(p, c, r, atOnce.data());
            for (std::size_t s = 1; s <= (c == STANDING ? 1 : STOPS); ++s)
            {
                Option const o = OptionOf(c, s - 1);
                walkable[o] = open;
                // Each option on its own, track by track: the rule's shared computation must give the same number
                breaks[o][r] = RankBreak(p, c, r, c == STANDING ? INTERVALS : s);
                same = same && std::fabs(atOnce[s - 1] - breaks[o][r]) <= 1e-5f;
            }
        }
    }
    Check(2, same, "the breaks of all stops at once differ from each stop on its own");
    CheckOrder(out, walkable, breaks, p.ranks.data(), p.rankCount, last);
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
// the ground refused it, or ends within the second; the filter removed it; else, narrowing the filter's options rank by
// rank as the rule does, the first rank after which no option of a direction within 90 degrees of it is left
std::size_t TurnCauseOf(Prepared const& p, std::size_t held, DirectionSet const& soon)
{
    if (refusedNow.Has(held))
        return TURN_GROUND;
    DirectionSet open;
    DirectionSet gaining;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (!refusedNow.Has(c))
        {
            open.Add(c);
            if (p.gains[c])
                gaining.Add(c);
        }
    DirectionSet set = gaining.Any() ? gaining : open;
    if (!set.Has(held))
        return TURN_FILTER;
    if (set.Without(soon).Any())
        set = set.Without(soon);
    if (!set.Has(held))
        return TURN_GROUND;
    std::array<bool, OPTIONS> equal{};
    for (Option o = 0; o < STANDING_OPTION; ++o)
        equal[o] = set.Has(CandidateOf(o));
    std::array<std::array<float, STOPS>, CANDIDATES_MAX> breaks{};
    for (std::size_t i = 0; i < p.rankCount; ++i)
    {
        std::size_t const r = p.ranks[i];
        for (std::size_t c = 0; c < DIRECTIONS; ++c)
            if (set.Has(c))
                StopBreaks(p, c, r, breaks[c].data());
        float best = std::numeric_limits<float>::max();
        for (Option o = 0; o < STANDING_OPTION; ++o)
            if (equal[o])
                best = std::min(best, breaks[CandidateOf(o)][StopOf(o)]);
        float const limit = best + Tolerance(best);
        bool near = false;
        for (Option o = 0; o < STANDING_OPTION; ++o)
        {
            equal[o] = equal[o] && breaks[CandidateOf(o)][StopOf(o)] <= limit;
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
    DirectionSet all;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        all.Add(c);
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
    DirectionSet const options = FilterSet(p, refusedNow, out.endsSoon);
    bool clear = false;
    bool clip = false;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (options.Has(c))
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
        gains = gains || (!refusedNow.Has(c) && GainsOn(p, c));
    if (gains)
    {
        Point const end = Add(Point{p.bot.x, p.bot.y}, Scale(Direction(d.candidate), p.bot.speed * HORIZON_SECONDS));
        Check(17, GainsOn(p, d.candidate) && HomeSum(p, end.x, end.y) >= HomeSum(p, p.bot.x, p.bot.y) - 1e-4,
              "the distance from the chasers' homes shrinks where a direction gains");
    }
    if (IsDirection(previous) && !Within90(d.candidate, static_cast<std::size_t>(previous)))
    {
        std::size_t const cause = TurnCauseOf(p, static_cast<std::size_t>(previous), out.endsSoon);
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
            BotTrack(p.bot, c, bot.data(), INTERVALS, p.moveSeconds);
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
        if (entry.kind != Kind::FartherThan && entry.kind != Kind::Within)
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

// Why a world that stands still alternates under a commitment: neighbouring directions, inside the turn that is free,
// or a wall, harmful ground or a circle that ended the commitment
std::array<long, 2> committedWobbles{};

// Invariant 65's truth: what the heading meets within COMMIT_LOOK_SECONDS, by samples. 1 something, 0 nothing, -1 too
// near a boundary to say
int MeetsAhead(World const& world, Prepared const& p, std::size_t heading)
{
    constexpr int samples = 240;
    Point const from{p.bot.x, p.bot.y};
    float const seconds = std::min(COMMIT_LOOK_SECONDS, p.moveSeconds);
    if (!Walkable(world, from, heading, p.bot.speed * seconds))
        return 1;
    int met = 0;
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        bool const danger = entry.rank == RankOf(Rank::FightDanger);
        bool const fresh = entry.source == DEFAULT_SOURCE;
        if (!p.measured[e] || entry.kind != Kind::FartherThan || (!danger && !fresh))
            continue;
        float range = entry.range;
        Point at{entry.x, entry.y};
        Point pace;
        if (entry.anchor == Anchor::Unit)
        {
            Unit const& unit = p.units[p.unitOf[e]];
            at = {unit.x, unit.y};
            if (unit.moving)
                pace = {std::cos(unit.moveAngle) * unit.allowedSpeed, std::sin(unit.moveAngle) * unit.allowedSpeed};
            if (!danger)
                range = unit.aggroReach + p.bot.petYards;
        }
        float const now = Length(Sub(at, from));
        float nearest = now;
        for (int i = 1; i <= samples; ++i)
        {
            float const t = COMMIT_LOOK_SECONDS * static_cast<float>(i) / static_cast<float>(samples);
            float const walked = p.bot.speed * seconds * static_cast<float>(i) / static_cast<float>(samples);
            nearest =
                std::min(nearest, Length(Sub(Add(at, Scale(pace, t)), Add(from, Scale(Direction(heading), walked)))));
        }
        bool const nearer = danger || nearest < now - COMMIT_EPS;
        if (nearest < range - COMMIT_EPS && nearer)
            return 1;
        if (nearest < range + COMMIT_EPS)
            met = -1;
    }
    return met;
}

// 65 (AV.13): the heading is given up for a turn of more than 30 degrees only after its time or for what it meets, and
// kept against the ranks only inside its time, for nothing met, and never by a fleeing bot. True: the world ended it
bool CheckCommit(World const& world, Input const& in, Output const& out, Run& run)
{
    std::uint8_t const last = in.memory.lastDirection;
    Decision const& d = out.decision;
    bool ended = false;
    if (last != NO_DIRECTION)
    {
        bool const young = in.nowMs - run.headedAt < in.commitMs;
        int const met = MeetsAhead(world, out.prepared, last);
        ended = met != 0;
        if (out.committed)
            Check(65, young && met != 1 && d.move == Move::Go && d.candidate == last && !out.prepared.flees,
                  "a heading was kept past its time, into something it meets, or by a fleeing bot");
        else if (d.move == Move::Go && StepsApart(d.candidate, last) > 2 && !out.prepared.flees)
            Check(65, !young || met != 0, "a heading was given up inside its time and met nothing");
    }
    if (d.move == Move::Go && (last == NO_DIRECTION || StepsApart(d.candidate, last) > 2))
        run.headedAt = in.nowMs;
    return ended;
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
    in.dangerRank = RankOf(Rank::FightDanger);
    in.commitMs = playCommitMs;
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
        // A commitment looks farther than the order's stretch: its answer refuses no direction
        if (!Passes(answer, yards) && yards <= world.bot.speed * ORDER_SECONDS)
            refusedNow.Add(NearestDirection(angle));
        return answer;
    };
    refusedNow = {};
    std::size_t const before = allocations;
    Output const out = Decide(in, ground);
    std::size_t const allocated = allocations - before;
    // Standing folds as it did with 24 candidates, whatever CANDIDATES_MAX is
    std::uint64_t const folded =
        static_cast<std::uint64_t>(
            (out.decision.move == Move::Stand ? static_cast<int>(DIRECTIONS) : MoveValue(out.decision)) + 2) |
        static_cast<std::uint64_t>(out.report.state) << 8 | static_cast<std::uint64_t>(out.groundTests) << 16 |
        static_cast<std::uint64_t>(out.refused) << 24 | static_cast<std::uint64_t>(out.report.noProgress) << 32;
    if (fingerprinting && !out.prepared.flees)
        Fold(fingerprint, folded);
    else if (fingerprintingRest)
        Fold(out.prepared.flees ? fleeingFingerprint : headingFingerprint,
             folded | static_cast<std::uint64_t>(out.report.enteredCount) << 33 |
                 static_cast<std::uint64_t>(out.fleeLooks) << 40 | static_cast<std::uint64_t>(out.committed) << 48 |
                 static_cast<std::uint64_t>(out.looked) << 49 | static_cast<std::uint64_t>(out.decision.last) << 50);
    GroundLog again;
    auto groundAgain = [&](float angle, float yards)
    {
        ++again.calls;
        return GroundOf(world, from, angle, yards);
    };
    Output const twin = Decide(in, groundAgain);
    // Jumps on offer whose arcs never land: the same decision on the same ground (19, 67)
    if (mutant == Mutant::None)
    {
        Input offered = in;
        offered.jumps = Jumps::Any;
        Output const same = Decide(offered, groundAgain, [](ArcAsk const&) { return ArcAnswer{}; });
        Check(19, SameOutput(out, same) && same.groundTests == out.groundTests && same.refused == out.refused,
              "jumps on offer that never land changed a decision");
        arcsOffered += same.arcs;
        again.calls = twin.groundTests;
    }

    Decision const& d = out.decision;
    Prepared const& p = out.prepared;
    Trace(out, currentStep);
    // 1
    if (d.move == Move::Go)
    {
        bool const tested = log.calls > 0 && log.angle == d.angle && log.yards == d.yards &&
                            Passes(log.answer, d.yards) && log.answer.endX == d.endX && log.answer.endY == d.endY &&
                            log.answer.endZ == d.endZ &&
                            d.yards == world.bot.speed * std::min(ORDER_SECONDS, p.moveSeconds);
        Check(1, tested, "an order for a stretch the ground did not pass in full");
    }
    // 2, 3
    CheckRanks(world, out, in.memory.lastDirection);
    // 4: a bot stands for its swings only when it has gone to and fro
    Point3 const stands{world.bot.x, world.bot.y, world.bot.z};
    bool const rests = out.rests && d.move == Move::Stand;
    Check(4, !rests || run.swings.ToAndFro(stands), "a bot that did not go to and fro was stopped");
    run.swings.Note(p.flees || d.move != Move::Go ? -1 : d.candidate, DIRECTIONS, stands, rests);
    // 65
    bool const commitEnded = in.commitMs && CheckCommit(world, in, out, run);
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
    bool const forced =
        alternates && ((IsDirection(run.previous[1]) && refusedNow.Has(static_cast<std::size_t>(run.previous[1]))) ||
                       (IsDirection(value) && run.previousRefused.Has(static_cast<std::size_t>(value))));
    // AT.8: a carried step is no move of the layer; the history stays as it was before it
    if (!carriedStep)
    {
        bool const refusedLast =
            IsDirection(run.previous[1]) && refusedNow.Has(static_cast<std::size_t>(run.previous[1]));
        if (isStatic && !p.flees && run.swings.Add(value, refusedLast || lastForcedOff, DIRECTIONS))
            CountSwing(run.swings);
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
            // Under a commitment another alternation may have one of two reasons (committedWobbles), at most
            // COMMIT_WOBBLES times a world: a bot that turns for ever has the same reasons (AV.40)
            bool reasoned = false;
            if (in.commitMs && alternates && !forced && !sidestep && !inside && IsDirection(value) &&
                IsDirection(run.previous[1]))
            {
                bool const beside = StepsApart(static_cast<std::size_t>(value),
                                               static_cast<std::size_t>(run.previous[1])) <= COMMIT_FREE_STEPS;
                reasoned = (beside || commitEnded || run.endedBefore) && ++run.reasoned <= COMMIT_WOBBLES;
                if (reasoned)
                    ++committedWobbles[beside ? 0 : 1];
            }
            if (alternates && Traced())
                std::printf("   invariant 4: %d -> %d -> %d, %s\n", run.previous[0], run.previous[1], value,
                            forced     ? "exempt: the ground forced the return"
                            : sidestep ? "exempt: a sidestep forced by a rank that can be kept"
                            : inside   ? "exempt: the one wobble getting out of something every option breaks"
                            : reasoned ? "beside the heading, or its commitment ended"
                                       : "FAILS");
            Check(4, !alternates || forced || sidestep || inside || reasoned,
                  "the direction alternates in a world that does not change");
        }
        run.previous[0] = run.previous[1];
        run.previous[1] = value;
        run.previousRefused = refusedNow;
        run.previousForcedOff = lastForcedOff;
        run.previousInside = insideNow;
        run.endedBefore = commitEnded;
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
          allocated == 0 && log.calls == out.groundTests &&
              out.groundTests <= p.candidates + (out.looked ? 1 : 0) + out.fleeLooks && out.fleeLooks <= DIRECTIONS &&
              out.groundTests <= out.refused + 1 + (out.looked ? 1 : 0) + out.fleeLooks && p.unitCount <= UNITS_MAX &&
              p.listCount <= LIST_MAX && p.entryCount <= ENTRIES_MAX,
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
        Point const to = Add(from, Scale(Direction(d.candidate), std::min(world.bot.speed * STEP_SECONDS, d.yards)));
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

// What the script does to the list and the bot at a step
void PlayScript(World& world, Script& script, List& list, std::uint32_t now, int step)
{
    bool const renewing = script.stopRenewAt < 0 || step < script.stopRenewAt;
    if (step % RENEW_STEPS == 0 && renewing && !script.walk.empty())
        Replace(list, SOURCE_WALK, script.walk.data(), script.walk.size(), now, RENEW_LAPSE_MS);
    bool const casting = step == script.castAt || (script.castAt >= 0 && script.castEvery > 0 && step > script.castAt &&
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
        Replace(list, SOURCE_CAST, &hold, 1, now, 2400);
    }
    if (step == script.emptyAt)
    {
        Empty(list);
        script.stopRenewAt = step;
        script.castEvery = 0;
        Check(7, !Active(list), "a death left entries in the list");
    }
    world.bot.canMove = !(step >= script.stunFrom && step < script.stunTo);
    if (world.voidOn && step == world.voidEnds)
        world.voidOn = false;
}

template <typename Each>
Run Play(World& world, Script& script, int steps, Each&& each)
{
    Run run;
    for (int step = 0; step < steps; ++step)
    {
        currentStep = step;
        PlayScript(world, script, run.list, run.now, step);
        world.bot.carried = step >= script.carriedFrom && step < script.carriedTo;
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
    Check(66, heads(1.0f, 0.0f), "chased-late: with no late place the bot runs to the unit");
    in.chased = &seen;
    Check(66, heads(1.0f, 0.0f), "chased-late: an entry not marked keeps the unit where it is");
    reach.late = true;
    Check(66, heads(0.0f, 1.0f), "chased-late: a marked one runs to where it was");
    seen.id = 8;
    Check(66, heads(1.0f, 0.0f), "chased-late: another unit's late place counts for nothing");
    seen.id = 7;
    // A keep-out of the same unit, now beside the bot: it leaves the true place, not the seen one
    reach = UnitEntry(7, Kind::FartherThan, 30.0f, Rank::TestKeepOut);
    reach.source = SOURCE_WALK;
    reach.endsAtMs = 5000;
    runner.x = 3.0f;
    seen.x = -3.0f;
    seen.y = 0.0f;
    Check(66, heads(-1.0f, 0.0f), "chased-late: a keep-out holds from where the unit is");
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
    auto only = [](std::size_t direction)
    {
        DirectionSet set;
        set.Add(direction);
        return set;
    };
    std::array<float, DIRECTIONS> reached{};
    reached[3] = 1.5f;
    std::array<char, WOBBLE_TEXT_MAX> full{};
    WobbleCut const all = WobbleText(full.data(), full.size(), 2, STANDING, 2, out.prepared, only(3), reached.data());
    std::size_t const measured = out.prepared.rankStart[RANKS_MAX];
    Check(4, all.cut == 0 && all.written == measured && measured > 6, "wobble-row: the whole step fits a row");
    Check(4, std::strncmp(full.data(), "wobble 30 s 30 f", 16) == 0 && std::strstr(full.data(), " w45:1.5;"),
          "wobble-row: the moves, the facing and the walls lead");
    Check(4, !std::strchr(full.data(), ','), "wobble-row: a comma would split the row");
    std::array<char, 96> shortText{};
    WobbleCut const cut =
        WobbleText(shortText.data(), shortText.size(), 2, STANDING, 2, out.prepared, only(3), reached.data());
    char const* const plus = std::strstr(shortText.data(), " +");
    Check(4, cut.written > 0 && cut.cut > 0 && cut.written + cut.cut == measured && cut.length < shortText.size(),
          "wobble-row: a short room cuts entries and counts them");
    Check(4,
          plus && std::strncmp(full.data(), shortText.data(), static_cast<std::size_t>(plus - shortText.data())) == 0,
          "wobble-row: the cut keeps the highest ranks (the full text's head)");
    Check(4,
          Wobbles(2, 5, 2, {}, {}) && !Wobbles(2, 5, 2, {}, only(5)) && !Wobbles(2, 5, 2, only(2), {}) &&
              Wobbles(2, STANDING, 2, {}, {}) && !Wobbles(NO_MOVE_YET, 5, 2, {}, {}) && !Wobbles(2, 2, 2, {}, {}),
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
    WobbleCut const made = WobbleText(text.data(), text.size(), 0, 12, 0, out.prepared, {}, nullptr);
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

bool corridorsOnly = false;  // the mode `corridors`: every corridor that fails is printed

// Invariants 15 and 16 on generated corridors closed by two creatures whose radii meet where they stand: two melee
// creatures, the bot passes between them (where it crosses their line it is nearer the middle than half way to either);
// a caster and a melee creature whose radii barely overlap, the bot never enters the caster's. `only`: one of them
void CaseFleeCorridors(bool caster, std::uint32_t seed = SEED, int only = -1)
{
    currentCase = caster ? "flee-caster" : "flee-between";
    Generator g(seed + (caster ? 77u : 33u));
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
        if (only >= 0 && variant != only)
            continue;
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
        if (corridorsOnly && (!crossed || (caster ? nearestCaster < radius - ENTERED_YARDS
                                                  : std::fabs(crossing) >= half / 2.0f + HOLD_YARDS)))
            std::printf(
                "%s seed %u corridor %d: half %.2f radius %.2f ahead %.2f start %.2f home (%.1f, %.1f): %s, "
                "crossing y %.2f, %.2f yd into the caster\n",
                currentCase, seed, variant, half, radius, ahead, start, script.walk[0].x, script.walk[0].y,
                crossed ? "crossed" : "not crossed", crossing, caster ? radius - nearestCaster : 0.0f);
        if (caster)
            Check(16, crossed && nearestCaster >= radius - ENTERED_YARDS,
                  "flee-caster: the bot entered the caster's radius where the melee creature's would do");
        else
            // AV.47: the held heading (AS.22) may bring it HOLD_YARDS nearer to one of the two, as in invariant 2
            Check(15, crossed && std::fabs(crossing) < half / 2.0f + HOLD_YARDS,
                  "flee-between: the bot did not pass between the two melee creatures");
    }
    if (!tally.quiet && only < 0)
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
    // AZ20b: the stay of a bot that only stood ends with a walk of its own; no other stay does, no stop or turn ends
    // it, and none while another source holds the bot too
    using Steering::Raw;
    for (bool const stood : {false, true})
        for (bool const beside : {false, true})
            for (Raw const raw : {Raw::Move, Raw::Turn, Raw::Own, Raw::Order})
            {
                List list;
                Entry stay;
                Replace(list, Steering::SourceValue(Steering::Source::Recover), &stay, 1, 0, 1000);
                if (beside)
                    Replace(list, Steering::SourceValue(Steering::Source::Flight), &stay, 1, 0, 1000);
                Check(20,
                      Steering::EndsStandStay(list, stood, raw) ==
                          (stood && !beside && (raw == Raw::Own || raw == Raw::Order)),
                      "a walk does not end the stay of a bot that stood, or another order or stay is let go");
            }
    Check(20, !Steering::EndsStandStay(List{}, true, Raw::Order), "a stay ends that does not hold");
    for (int bits = 0; bits < 1024; ++bits)
    {
        WatchIn in;
        in.posted = (bits & 512) != 0;
        in.moves = (bits & 1) != 0;
        in.inFight = (bits & 2) != 0;
        in.ghost = (bits & 4) != 0;
        in.aboard = (bits & 8) != 0;
        in.inFlight = (bits & 16) != 0;
        in.resting = (bits & 32) != 0;
        in.sick = (bits & 64) != 0;
        in.ordered = (bits & 128) != 0;
        in.guarded = (bits & 256) != 0;
        bool const afoot = (bits & 28) == 0;
        // AS15 (AS.56): a resting bot is watched standing and through the combat flag; a sick one with the flag down
        // AV4d: so is one that only stands with its walk's order (a mount's cast), and its watch does not look
        // AV4e: the order keeps the watch armed through a fight too, where only a recovery's watch looks
        // AZ20b: and one that only stands, where nobody else has a say: its look is not the walk's
        bool const expected =
            afoot && (in.resting || in.ordered || (!in.inFight && (in.moves || in.sick || in.guarded || in.posted)));
        bool const stands = bits == 256 || bits == 768;
        Check(20, Stands(in) == stands, "another bot than one that only stands is looked at as one, or that is not");
        // LI27e: one that only stands in a dungeon is looked at too, and never counts as one the watch may lead off
        Check(20, Posted(in) == (bits == 512), "another bot than one that only stands in a dungeon is posted");
        Check(20, Watches(in) == expected,
              "the watch arms other than on a move outside a fight or for a recovering bot, alive, afoot");
        Check(20, Looks(in) == (afoot && (in.resting || stands || (!in.inFight && (in.moves || in.sick)))),
              "the watch looks while its bot only stands on its walk, or in a fight");
        if ((bits & 992) == 0)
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

// LI27e: the bot stands in a dungeon. A creature that comes within 30 yd wakes it once; one it knows wakes it again
// when its reach comes over the bot, and not at each look after that; a friend, and one out of both, never
void CasePostNotice()
{
    currentCase = "post-notice";
    Watcher bot;
    std::array<Unit, 3> units{WatchUnit(1, {40.0f, 0.0f}, 10.0f), WatchUnit(2, {0.0f, 25.0f}, 10.0f),
                              WatchUnit(3, {3.0f, 0.0f}, 10.0f)};
    units[2].side = Side::Ally;
    AttentionList known;
    bool reached = false;
    auto const look = [&]()
    {
        PostNotice const notice = NoticeAtPost(bot, units.data(), units.size(), known, reached);
        known = Attend(bot, units.data(), units.size());
        reached = notice.reached;
        return notice;
    };
    PostNotice notice = look();
    Check(21, notice.wakes && notice.unit == 1 && !notice.reached, "post-notice: a creature 25 yd off is not noticed");
    Check(21, !look().wakes, "post-notice: a creature that stands there wakes the bot again");
    units[0].x = 28.0f;
    notice = look();
    Check(21, notice.wakes && notice.unit == 0, "post-notice: a second creature that comes is not noticed");
    units[1].y = 11.0f;
    notice = look();
    Check(21, notice.wakes && notice.unit == 1 && notice.reached,
          "post-notice: a known creature that comes near wakes nobody");
    Check(21, !look().wakes, "post-notice: a creature that stays near wakes the bot at each look");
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

// What a walk asks of a way (AS18a). The truth below is the test's own geometry, written apart from the rule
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

Way WayTo(std::vector<Point> const& points)
{
    Way way;
    for (Point const& point : points)
        way.points[way.count++] = point;
    return way;
}

// Invariant 23; true when the creature is on the way
bool CheckOnWay(Way const& way, Unit const& unit, float pet)
{
    Point centre;
    Point velocity;
    float radius = 0.0f;
    bool const has = TruthKeepOut(unit, pet, centre, radius, velocity);
    Point const later = Add(centre, Scale(velocity, ATTENTION_SECONDS));
    float const off = has ? TruthFromWay(way, centre, later) : std::numeric_limits<float>::max();
    bool const on = OnWay(unit, pet, way);
    if (off >= radius + WALK_EPS)
        Check(23, !on, "a creature off the way that does not approach is on it");
    if (off <= radius - WALK_EPS)
        Check(23, on, "a creature on the way is off it");
    return on;
}

// Whether the walk's entries begin with its place and drop the keep-out of the creature
bool DropsKeepOut(Met const& met)
{
    std::array<Entry, LIST_MAX> entries{};
    std::size_t const count = WalkEntries({25.0f, 0.0f}, &met, 1, RankOf(Rank::Walk), entries.data(), entries.size());
    return count == 2 && entries[0].kind == Kind::Within && entries[1].kind == Kind::DefaultDrop &&
           entries[1].anchor == Anchor::Unit && entries[1].unitId == met.unit.id;
}

void CaseWalkOff()
{
    currentCase = "walk-off";
    Way const road = WayTo({{0.0f, 0.0f}, {80.0f, 0.0f}});
    Check(23, !CheckOnWay(road, WatchUnit(1, {25.0f, 9.0f}, 5.0f), 0.0f), "walk-off: one beside the road is on it");
    Check(23, CheckOnWay(road, WatchUnit(2, {25.0f, 1.0f}, 5.0f), 0.0f), "walk-off: one on the road is not on it");
    Check(23, CheckOnWay(road, WatchUnit(1, {25.0f, 9.0f}, 5.0f), 2.0f), "walk-off: the pet's yards do not count");
    Unit comes = WatchUnit(3, {25.0f, 14.0f}, 5.0f);
    comes.moving = true;
    comes.moveAngle = -TWO_PI / 4.0f;
    comes.allowedSpeed = 2.5f;
    Check(23, CheckOnWay(road, comes, 0.0f), "walk-off: one that walks onto the road is not on it");
}

void CaseWalkTarget()
{
    currentCase = "walk-target";
    Met met;
    met.unit = WatchUnit(1, {20.0f, 1.0f}, 8.0f);
    Check(24, !DropsKeepOut(met), "walk-target: the walk drops the keep-out of any creature");
    met.wanted = true;
    Check(24, DropsKeepOut(met), "walk-target: the walk's entries keep the default keep-out of the order's target");

    currentCase = "walk-take";
    met.judged = Judged::Take;
    Check(25, Takeable(met), "walk-take: a take is none");
    met.judged = Judged::Leave;
    Check(25, !Takeable(met), "walk-take: a creature to leave is a take");
    met.judged = Judged::Unknown;
    Check(25, !Takeable(met), "walk-take: an unknown judgement is a take");
}

// Invariant 32, AS18b's flap on lab10: a creature 35 yd off with a reach of 18 yd has attention only while the bot
// walks towards it, and the layer's move round turns the bot's heading
void CaseWalkSource()
{
    currentCase = "walk-source";
    Way const along = WayTo({{20.0f, 4.0f}, {20.0f, 0.0f}, {100.0f, 0.0f}});
    std::array<Unit, 1> const far{WatchUnit(7, {55.0f, 0.0f}, 18.0f)};
    Watcher side;
    side.x = 20.0f;
    side.y = 4.0f;
    side.velocity = {0.0f, 7.0f};
    AttentionList const lost = Attend(side, far.data(), far.size());
    AttentionList const walking = Attend(AlongWay(side, along, 7.0f), far.data(), far.size());
    Check(32, lost.count == 0 && walking.count == 1,
          "walk-source: a held walk's attention follows the move round, not the bot walking its rest");

    List list;
    Entry entry;
    entry.anchor = Anchor::Point;
    entry.kind = Kind::Within;
    entry.range = WAY_POINT_YARDS;
    Replace(list, 2, &entry, 1, 0, 1000);
    Check(0, Holds(list, 2) && !Holds(list, 1), "walk-source: Holds does not name the source with entries alone");
}

// Invariant 23 over generated ways of 1 to 10 legs, each with 6 creatures near it
void SearchWalk(int worlds, bool record)
{
    long on = 0;
    long failedWorlds = 0;
    currentCase = "walk-search";
    for (int n = 0; n < worlds; ++n)
    {
        currentSeed = WALK_SEED + static_cast<std::uint32_t>(n) * 7919u;
        Generator g(currentSeed);
        long const failedBefore = tally.failed;
        std::vector<Point> points{{g.Range(-50.0f, 50.0f), g.Range(-50.0f, 50.0f)}};
        float heading = g.Range(0.0f, TWO_PI);
        for (int legs = g.Int(1, 10); legs > 0; --legs)
        {
            points.push_back(
                Add(points.back(), Scale(Point{std::cos(heading), std::sin(heading)}, g.Range(2.0f, 25.0f))));
            heading += g.Range(-1.0f, 1.0f);
        }
        Way const way = WayTo(points);
        for (std::uint64_t id = 1; id <= 6; ++id)
        {
            Point const base = points[static_cast<std::size_t>(g.Int(0, static_cast<int>(points.size()) - 1))];
            float const angle = g.Range(0.0f, TWO_PI);
            Point const place = Add(base, Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(0.0f, 30.0f)));
            Unit unit = WatchUnit(id, place, g.Range(4.0f, 25.0f));
            unit.state = g.Chance(0.85f) ? UnitState::Free : static_cast<UnitState>(g.Int(0, 3));
            unit.targetsBot = g.Chance(0.05f);
            unit.moving = g.Chance(0.3f);
            unit.moveAngle = g.Range(0.0f, TWO_PI);
            unit.allowedSpeed = g.Range(1.0f, 7.0f);
            on += CheckOnWay(way, unit, g.Chance(0.3f) ? g.Range(2.0f, 6.0f) : 0.0f) ? 1 : 0;
        }
        if (tally.failed != failedBefore)
        {
            ++failedWorlds;
            if (record && counterexamples++ < 10)
                std::printf("counterexample: walk world seed %u\n", currentSeed);
        }
    }
    if (record)
        std::printf("walk search: %d ways from seed %u, %ld of %d creatures on them; %ld ways failed\n", worlds,
                    WALK_SEED, on, worlds * 6, failedWorlds);
}

// Invariant 55 (AT61b): the end the bot's point order walks to. The travel walk orders its carried path's end short of
// its own end: that order walks on to the walk's own end. A noted walk's end reaches no other order
void CaseOrderEnd()
{
    currentCase = "order-end";
    WalkEnd const noted{{56.0f, 0.0f}, {91.0f, 0.0f}, true};
    Check(55, OrderEndOf({56.0f, 0.0f}, noted).x == 91.0f, "order-end: a noted walk's order ends at its own end");
    Check(55, OrderEndOf({56.0f, 0.0f}, WalkEnd{}).x == 56.0f, "order-end: a plain order ends at its point");
    Check(55, OrderEndOf({20.0f, 5.0f}, noted).x == 20.0f, "order-end: another order gets the noted walk's end");
}

// Invariant 46 (AT60): a creature running home across the way, its home on it, keeps no one out, is on no way and is
// near no resting bot
void CaseBusy()
{
    currentCase = "busy";
    Unit busy = WatchUnit(1, {20.0f, 6.0f}, 8.0f);
    busy.state = UnitState::RunsHome;
    busy.homeX = 20.0f;
    busy.homeY = 0.0f;
    Watcher resting;
    resting.x = 20.0f;
    Point centre;
    float radius = 0.0f;
    Check(46,
          !KeepOutOf(busy, 0.0f, centre, radius) && !RecoveryNear(resting, busy) &&
              !OnWay(busy, 0.0f, WayTo({{0.0f, 0.0f}, {60.0f, 0.0f}})),
          "busy: a creature running home onto the way keeps the bot out, is on the way or is near");
}

// Invariants 48 to 50 (AT62, §3.13 rule 4): the attack begins
void CaseChosen()
{
    // Invariant 48: the fight opens exactly within OPEN_YARDS and in sight; a creature out of either is chosen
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
// clock's wrap, and ends at the bound, at a fight's begin and at the creature's death; the walk never opens its fight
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

// A walk along a way (awareness-supervised INTERFACE.md §3): the way's next point is handed over once the last is
// within WAY_PASSED_YARDS, as the choice counts it
struct WayRun
{
    int steps = 0;  // until the way's end; the most when it was not reached
    bool arrived = false;
    float farthest = 0.0f;  // along the x axis
    std::vector<float> margins;
};

WayRun WalkWay(World& world, std::vector<Point> const& way, std::vector<WayEdge> const& edges, int most)
{
    WayRun out;
    Run run;
    std::size_t next = 0;
    std::array<Entry, LIST_MAX> entries{};
    for (; out.steps < most; ++out.steps)
    {
        while (next < way.size() && DistanceTo(world, way[next]) < WAY_PASSED_YARDS)
            ++next;
        out.arrived = next == way.size();
        if (out.arrived)
            break;
        std::size_t const count =
            WayEntries(way[next], edges.data(), edges.size(), RankOf(Rank::Walk), entries.data(), entries.size());
        Replace(run.list, SOURCE_WALK, entries.data(), count, run.now, RENEW_LAPSE_MS);
        currentStep = out.steps;
        Output const step = PlayStep(world, run, world.isStatic);
        out.margins.clear();
        for (std::size_t e = step.prepared.listCount; e < step.prepared.entryCount; ++e)
            out.margins.push_back(step.prepared.entries[e].range -
                                  world.bodies[e - step.prepared.listCount].unit.aggroReach);
        out.farthest = std::max(out.farthest, world.bot.x);
    }
    currentStep = -1;
    return out;
}

// Invariant 62: with a way under it a keep-out is judged only as far as the move goes; invariant 63: the margin of a
// gap the way goes through; invariant 64: the bot turns the corner of a way
void CaseWay()
{
    currentCase = "way-far";
    {
        // A corridor with a creature's circle across it from 12 yd on: the bot walks up to it and stands there
        World world = OpenWorld({0.0f, 0.0f});
        world.isStatic = true;
        world.walls.push_back({{-1.0f, 2.0f}, {40.0f, 2.0f}});
        world.walls.push_back({{-1.0f, -2.0f}, {40.0f, -2.0f}});
        world.walls.push_back({{-1.0f, -2.0f}, {-1.0f, 2.0f}});
        world.bodies.push_back(Enemy(1, {22.0f, 0.0f}, 7.0f));
        World hidden = world;
        WayRun const run = WalkWay(world, {{35.0f, 0.0f}}, {}, 40);
        Check(62, !run.arrived && run.farthest >= 8.0f && run.farthest <= 12.0f + EPS,
              "way-far: the bot walks up to a circle across its way, not into it");
        hidden.bodies[0].unit.inSight = false;
        hidden.bodies[0].unit.unseenSeconds = 10.0f;
        World stranger = hidden;
        WayRun const known = WalkWay(hidden, {{35.0f, 0.0f}}, {{1, 2.0f}}, 40);
        Check(62, !known.arrived && known.farthest >= 8.0f && known.farthest <= 12.0f + EPS,
              "way-far: nor into one it knows and does not see now");
        Check(62, WalkWay(stranger, {{35.0f, 0.0f}}, {}, 40).arrived,
              "way-far: one out of sight that the walk does not name keeps nothing out (AT.5)");
    }
    currentCase = "way-gap";
    {
        // Two circles, the way between them `edge` from each: the layer's own 3 yd leave no way through. `turn`: the
        // way's angle, between two of the layer's directions
        auto const gap = [](float edge, float turn)
        {
            float const c = std::cos(turn);
            float const s = std::sin(turn);
            auto const at = [c, s](float x, float y) { return Point{c * x - s * y, s * x + c * y}; };
            World world = OpenWorld({0.0f, 0.0f});
            world.isStatic = true;
            world.walls.push_back({at(-2.0f, 6.0f), at(50.0f, 6.0f)});
            world.walls.push_back({at(-2.0f, -6.0f), at(50.0f, -6.0f)});
            world.walls.push_back({at(-2.0f, -6.0f), at(-2.0f, 6.0f)});
            world.bodies.push_back(Enemy(1, at(20.0f, 10.0f + edge), 10.0f));
            world.bodies.push_back(Enemy(2, at(20.0f, -10.0f - edge), 10.0f));
            return WalkWay(world, {at(40.0f, 0.0f)}, {{1, edge}, {2, edge}}, 60);
        };
        Check(63, gap(2.0f, 0.0f).arrived && gap(2.0f, TWO_PI / 48.0f).arrived,
              "way-gap: the bot goes through a gap its way goes through");
        WayRun const narrow = gap(0.4f, 0.0f);
        Check(63, !narrow.arrived && narrow.margins == std::vector<float>(2, WAY_MARGIN_YARDS),
              "way-gap: no margin under 1 yd");
        Check(63, gap(5.0f, 0.0f).margins == std::vector<float>(2, AGGRO_MARGIN_YARDS),
              "way-gap: a way that passes farther off leaves the layer's margin");
    }
    currentCase = "way-corner";
    {
        // A passage of 3 yd with a right angle: beyond the corner's point the floor ends after 1 yd
        World world = OpenWorld({0.0f, 0.0f});
        world.isStatic = true;
        world.walls.push_back({{-2.0f, -1.5f}, {9.5f, -1.5f}});
        world.walls.push_back({{9.5f, -1.5f}, {9.5f, 14.0f}});
        world.walls.push_back({{-2.0f, 1.5f}, {6.5f, 1.5f}});
        world.walls.push_back({{6.5f, 1.5f}, {6.5f, 14.0f}});
        WayRun const run = WalkWay(world, {{8.0f, 0.0f}, {8.0f, 12.0f}}, {}, 60);
        Check(64, run.arrived && run.steps <= 25, "way-corner: the bot turns the corner without a stand");
        // A hair farther from the point than it is passed at
        World hair = OpenWorld({0.0f, 0.0f});
        hair.isStatic = true;
        WayRun const on = WalkWay(hair, {{WAY_PASSED_YARDS + 0.0009f, 0.0f}, {0.5f, 12.0f}}, {}, 40);
        Check(64, on.arrived, "way-corner: the bot stands a hair before a point of its way");
    }
}

// Invariant 75 (water-movement WM13): a unit that cannot come to where the bot is goes no farther than its shore, and
// its reach ends there; one that can is not held by it. The shore's place by the test's own line
void CaseShore()
{
    currentCase = "shore";
    // The bot at 0, the unit at 20 yd; water from the bot up to `edge`
    auto const shore = [](bool enters, bool leaves, bool botWet, float edge, int* reads = nullptr)
    {
        return ShoreYards(enters, leaves, botWet, 20.0f,
                          [&](float share)
                          {
                              if (reads)
                                  ++*reads;
                              return (20.0f - 20.0f * share < edge) == botWet;
                          });
    };
    for (float const edge : {1.0f, 4.0f, 9.3f, 17.0f})
    {
        int reads = 0;
        float const flyer = shore(false, true, true, edge, &reads);
        float const fish = shore(true, false, false, edge);
        Check(75, flyer >= 20.0f - edge && flyer <= 20.0f - edge + 0.32f && fish == flyer && reads <= 11,
              "shore: the ground of a unit does not end at the water's edge");
        reads = 0;
        Check(75,
              shore(true, true, true, edge, &reads) == NO_SHORE_YARDS &&
                  shore(true, true, false, edge) == NO_SHORE_YARDS &&
                  shore(true, false, true, edge) == NO_SHORE_YARDS &&
                  shore(false, true, false, edge) == NO_SHORE_YARDS && !reads,
              "shore: one that can come to the bot is stopped");
    }
    Check(75, shore(false, true, true, 30.0f) == 0.0f, "shore: a unit over the water it cannot enter comes on");

    // A chaser 10 yd off whose shore is 1 yd before it, and one without a shore
    auto const chase = [](float shoreYards)
    {
        Body chaser = Enemy(1, {10.0f, 0.0f});
        chaser.unit.targetsBot = true;
        chaser.unit.state = UnitState::FightsBot;
        EndAtShore(chaser.unit, shoreYards);
        return chaser.unit;
    };
    std::array<Point, INTERVALS + 1> still{};
    std::array<Point, INTERVALS + 1> track;
    for (float const yards : {1.0f, 4.0f, NO_SHORE_YARDS})
    {
        UnitTrack(chase(yards), still.data(), track.data());
        // It closes to 5 yd at 7 yd/s, in half a second 3.5 yd, unless its shore comes first
        Check(75,
              std::fabs(track[1].x - (10.0f - std::min(yards, 3.5f))) < 1e-4f &&
                  std::fabs(track[INTERVALS].x - (10.0f - std::min(yards, 5.0f))) < 1e-4f,
              "shore: a chaser does not end at its shore, or ends without one");
    }
    auto const decide = [](Unit const& unit, std::vector<Entry> const& entries)
    {
        Input in;
        in.bot.canMove = true;
        in.bot.speed = 7.0f;
        in.units = &unit;
        in.unitCount = 1;
        in.entries = entries.data();
        in.entryCount = entries.size();
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.nowMs = 1000;
        return Decide(in,
                      [](float angle, float yards)
                      {
                          GroundAnswer answer;
                          answer.status = Ground::Floor;
                          answer.reached = yards;
                          answer.endX = yards * std::cos(angle);
                          answer.endY = yards * std::sin(angle);
                          return answer;
                      });
    };
    std::vector<Entry> const keep{UnitEntry(1, Kind::FartherThan, 8.0f, Rank::TestKeepOut)};
    Check(75, decide(chase(1.0f), keep).decision.move == Move::Stand, "shore: the bot leaves one that cannot come");
    Check(75, decide(chase(NO_SHORE_YARDS), keep).decision.move == Move::Go, "shore: the bot waits for one that comes");

    // A reach of 18 yd, 20 yd off: the keep-out with its margin holds the bot off, and cut at a shore 12 yd from the
    // unit it does not, moving towards the bot or not; at 18 yd it is whole
    for (bool const moving : {false, true})
    {
        auto const free = [moving](float shoreYards)
        {
            Unit unit = Enemy(1, {20.0f, 0.0f}, 18.0f).unit;
            unit.moving = moving;
            unit.moveAngle = TWO_PI / 2.0f;
            EndAtShore(unit, shoreYards);
            return unit;
        };
        std::vector<Entry> const here{PointEntry({0.0f, 0.0f}, Kind::Within, 1.0f, Rank::TestPlace)};
        Check(75, decide(free(12.0f), here).decision.move == Move::Stand, "shore: a keep-out does not end there");
        Check(75, decide(free(18.0f), here).decision.move == Move::Go, "shore: a keep-out ends before its shore");
        Check(75, decide(free(NO_SHORE_YARDS), here).decision.move == Move::Go, "shore: a keep-out ends without one");
    }
}

// consolidation-5 CN26g: a walk nobody hears is let go at once, the same one once more only after REPEAT_MS; a heard
// one stands until the AI's turn that did not read it is over
void CaseLetGo()
{
    currentCase = "let-go";
    GivenUpWalk const walk{{10.0f, 20.0f}, 7};
    for (std::uint32_t const at : {0u, 1000u, 0xFFFFFC00u})
    {
        ForgottenWalk last;
        std::uint32_t const first = at ? at : 1;
        Check(0, !LetsGo(true, walk, first, last) && !LetsGo(true, walk, first + 60000, last), "a heard walk stands");
        Check(0, LetsGo(false, walk, first, last), "a walk nobody hears is let go at once");
        Check(0, !LetsGo(false, walk, first + REPEAT_MS - 1, last), "the same walk once more stands");
        Check(0, LetsGo(false, walk, first + REPEAT_MS, last), "after REPEAT_MS it is let go again");
        std::uint32_t const next = first + REPEAT_MS + 1;
        ForgottenWalk other = last;
        Check(0, LetsGo(false, {{10.0f + SAME_END_YARDS + 1.0f, 20.0f}, 7}, next, other), "another end");
        other = last;
        Check(0, LetsGo(false, {{10.0f, 20.0f}, 8}, next, other), "another creature");
        other = last;
        Check(0, !LetsGo(false, {{10.0f + SAME_END_YARDS - 1.0f, 20.0f}, 7}, next, other), "an end close by");

        // The owner dropped its record (or its driver stopped): nobody asks, turn after turn
        auto const letsGo = [&](GiveUpReader reader, std::uint32_t atMs, ForgottenWalk& noted)
        { return LetsGo(reader == GiveUpReader::Awaited, walk, atMs, noted); };
        ForgottenWalk unread;
        GiveUpReader reader = GiveUpReader::Awaited;
        EndTurn(reader, 0, 3);
        Check(0, !letsGo(reader, first, unread), "a give-up of this very turn waits for the next one");
        EndTurn(reader, 2, 3);
        Check(0, !letsGo(reader, first, unread), "a new give-up in a turn begun at another waits too");
        EndTurn(reader, 3, 3);
        Check(0, letsGo(reader, first, unread), "a heard give-up no turn reads is let go");
        GiveUpReader nobody = GiveUpReader::None;
        EndTurn(nobody, 3, 3);
        Check(0, nobody == GiveUpReader::None, "a walk without a record missed no reader");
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
    CaseShore();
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
    // Two of the 13 of 1,200 in which the bot ran into the pocket between the wall and the caster (AV6a)
    CaseFleeCorridors(true, 36000108, 1);
    CaseFleeCorridors(true, 6000018, 8);
    CaseFleeTurn();
    CaseMoment(true);
    CaseMoment(false);
    CaseWatchQuiet();
    CaseWatchReach();
    CaseWatchFriend();
    CaseRecoverNear();
    CasePostNotice();
    CaseWalkOff();
    CaseWalkTarget();
    CaseWalkSource();
    CaseOrderEnd();
    CaseBusy();
    CaseChosen();
    CaseLetGo();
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
        std::uint32_t const seed = playSeed + static_cast<std::uint32_t>(i) * 7919u;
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

// A search world with a way under its walk and the margins of some gaps
void MakeWayWorld(World& world, Script& script)
{
    MakeWorld(world, script);
    for (Entry& entry : script.walk)
        entry.way = entry.anchor == Anchor::Point;
    for (std::size_t u = 0; u < world.bodies.size() && script.walk.size() < LIST_MAX; u += 3)
        script.walk.push_back(
            UnitEntry(world.bodies[u].unit.id, Kind::DefaultMargin, world.rng.Range(-1.0f, 4.0f), Rank::Walk));
}

// The search's worlds again with a way under the walk: every invariant holds
void SearchWay(int worlds)
{
    for (int i = 0; i < worlds; ++i)
    {
        currentSeed = playSeed + static_cast<std::uint32_t>(i) * 7919u;
        currentCase = "way-search";
        World world(currentSeed);
        Script script;
        MakeWayWorld(world, script);
        Play(world, script, WORLD_STEPS, NoStep);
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

// Invariant 65 by hand: a bot that ran east for 0.4 s (or `headed` ms) and has its place in the north; the ways its
// heading ends, the way back and forth is counted, and the time by the bot's skill
void CaseCommitment()
{
    currentCase = "commitment";
    auto decide = [](World const& world, std::vector<Entry> const& list, std::uint32_t headed, Point place)
    {
        std::vector<Entry> entries = list;
        entries.push_back(PointEntry(place, Kind::Within, 2.0f, Rank::TestPlace));
        std::vector<Unit> units;
        for (Body const& body : world.bodies)
            units.push_back(body.unit);
        Input in;
        in.bot = world.bot;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = entries.size();
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.dangerRank = RankOf(Rank::FightDanger);
        in.commitMs = COMMIT_PLAY_MS;
        in.nowMs = 10000;
        in.memory.started = true;
        in.memory.lastDirection = 0;
        in.memory.headedAtMs = in.nowMs - headed;
        return Decide(in, [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); });
    };
    auto keeps = [](Output const& out)
    { return out.committed && out.decision.move == Move::Go && out.decision.candidate == 0; };
    auto turns = [](Output const& out)
    { return !out.committed && out.decision.move == Move::Go && out.decision.candidate != 0; };
    Point const north{0.0f, 40.0f};
    World open = OpenWorld({0.0f, 0.0f});
    open.bot.speed = 7.0f;
    Check(65, keeps(decide(open, {}, 400, north)), "a heading of 0.4 s was not kept");
    Check(65, turns(decide(open, {}, COMMIT_PLAY_MS, north)), "a heading was kept past its time");
    Output const slight = decide(open, {}, 400, {40.0f, 20.0f});
    Check(65, !slight.committed && slight.decision.candidate >= 1 && slight.decision.candidate <= 2,
          "a turn within 30 degrees was not free");
    Check(65, decide(open, {}, 400, {1.0f, 0.0f}).decision.move == Move::Stand, "a bot that wants to stand was held");
    World walled = open;
    walled.walls.push_back({{4.4f, -20.0f}, {4.4f, 20.0f}});  // the order's 3.5 yd pass, the 4.2 yd ahead do not
    Check(65, turns(decide(walled, {}, 400, north)), "a heading was kept towards a wall");
    Entry const fire = PointEntry({8.0f, 0.0f}, Kind::FartherThan, 4.0f, Rank::FightDanger);
    Check(65, turns(decide(open, {fire}, 400, north)), "a heading was kept into harmful ground");
    Entry const near = PointEntry({8.0f, 0.0f}, Kind::FartherThan, 4.0f, Rank::TestKeepOut);
    Check(65, keeps(decide(open, {near}, 400, north)), "another range ended a heading");
    World fresh = open;
    fresh.bodies.push_back(Enemy(1, {12.0f, 0.0f}, 9.0f));
    Check(65, turns(decide(fresh, {}, 400, north)), "a heading was kept into a fresh creature's circle");
    fresh.bodies[0].unit.aggroReach = 7.0f;
    Check(65, keeps(decide(fresh, {}, 400, north)), "a circle's margin ended a heading");
    fresh.bodies[0].unit.aggroReach = 9.0f;
    fresh.bodies[0].unit.targetsBot = true;
    fresh.bodies[0].unit.state = UnitState::FightsBot;
    Check(65, keeps(decide(fresh, {}, 400, north)), "a creature of the fight ended a heading");
    Entry const home = PointEntry({5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome);
    Check(65, turns(decide(open, {home}, 400, north)), "a fleeing bot was held");

    Check(65, CommitMs(0.0f) == 1200 && CommitMs(0.5f) == 850 && CommitMs(1.0f) == 500,
          "the worst bot keeps no 1.2 s, the middle no 0.85 s or the best no 0.5 s");
    bool shorter = true;
    for (int i = 1; i <= 98; ++i)
    {
        std::uint32_t const ms = CommitMs(static_cast<float>(i) / 98.0f);
        shorter = shorter && ms <= CommitMs(static_cast<float>(i - 1) / 98.0f) && ms < 1500;
    }
    Check(65, shorter, "more skill keeps a heading longer, or some skill beyond 1.5 s");

    auto quick = [](std::vector<std::pair<std::uint8_t, std::uint32_t>> const& moves)
    {
        QuickTurns turnsOf;
        for (auto const& [move, ms] : moves)
            turnsOf.Add(move, ms);
        return turnsOf.count;
    };
    std::uint8_t const stand = static_cast<std::uint8_t>(STANDING);
    Check(65,
          quick({{0, 200}, {6, 400}, {0, 600}}) == 1 && quick({{0, 200}, {6, 400}, {6, 1000}, {1, 1200}}) == 1 &&
              quick({{0, 200}, {6, 400}, {6, 1000}, {0, 1400}}) == 0 && quick({{0, 200}, {2, 400}, {0, 600}}) == 0 &&
              quick({{0, 200}, {stand, 400}, {0, 600}}) == 0 && quick({{0, 200}, {6, 400}, {0, 600}, {0, 800}}) == 1 &&
              quick({{23, 200}, {6, 400}, {0, 600}, {6, 800}}) == 2,
          "the quick back and forth is counted wrongly");
}

// The searches' worlds under a commitment, a part of their keep-outs harmful ground, and fleeing worlds
void SearchCommit(int worlds)
{
    playCommitMs = COMMIT_PLAY_MS;
    for (int i = 0; i < worlds; ++i)
        for (bool const way : {false, true})
        {
            currentSeed = playSeed + static_cast<std::uint32_t>(i) * 7919u;
            currentCase = "commit-search";
            World world(currentSeed);
            Script script;
            if (way)
                MakeWayWorld(world, script);
            else
                MakeWorld(world, script);
            if (i % 2)
                for (Entry& entry : script.walk)
                    if (entry.kind == Kind::FartherThan && entry.rank == RankOf(Rank::TestKeepOut))
                        entry.rank = RankOf(Rank::FightDanger);
            long const failedBefore = tally.failed;
            Play(world, script, WORLD_STEPS, NoStep);
            if (!tally.quiet && tally.failed > failedBefore && counterexamples++ < 10)
                std::printf("counterexample: commit world %u%s\n", currentSeed, way ? " with a way" : "");
        }
    currentSeed = 0;
    SearchFlee(FLEE_MUTANT_WORLDS, false);
    playCommitMs = 0;
}

// ---- Jumps (jump-movement JM13; INTERFACE.md §6, point 7): a world with heights, a fake arc, the hand cases

constexpr float JUMP_UP_SPEED = 7.9555473f;  // the game's
constexpr float GRAVITY = 19.29110527f;
constexpr float ARC_TICK = 0.01f;
constexpr float RUN_OFF_YARDS = 2.0f;      // how far a run-off walks on to the true edge
constexpr float STEP_UP_YARDS = 0.62f;     // a side higher than the feet by more stops an arc
constexpr float FALL_FREE_YARDS = 14.57f;  // a landing costs 0.018 of the maximum health a yard, less 0.2426
constexpr std::uint8_t MAIN_FLOOR = 1;
constexpr std::uint8_t GOAL_FLOOR = 2;
constexpr std::uint8_t APART = 0;

struct JumpWorld
{
    World world{SEED};
    Script script;
    Jumps jumps = Jumps::Any;
    float health = 1.0f;         // the current health's share of the maximum
    float fallSpeedMax = 1e9f;   // a slow fall's
    float band = NO_BAND_YARDS;  // the height band of its creatures
    bool turned = false;         // mirrored, or turned by some directions
    bool onFloor = false;        // its creatures stand on the floor where they are, else where their z says
};

// One arc against the world: ticks of 10 ms, landing on the first top met
ArcAnswer ArcOf(JumpWorld const& jw, ArcAsk const& ask)
{
    World const& world = jw.world;
    ArcAnswer answer;
    Point const dir{std::cos(ask.angle), std::sin(ask.angle)};
    Point at = Add(Point{world.bot.x, world.bot.y}, Scale(dir, ask.runUp));
    float const speed = world.bot.speed;
    float feet = HeightAt(world, at);
    answer.seconds = ask.runUp / speed;
    float up = ask.takeOff == TakeOff::Jump ? JUMP_UP_SPEED : 0.0f;
    auto const blocked = [&](Point to)
    {
        return std::any_of(world.walls.begin(), world.walls.end(),
                           [&](Wall const& wall) { return Crosses(at, to, wall); });
    };
    float walked = 0.0f;
    for (bool edge = ask.takeOff == TakeOff::Jump; !edge;)
    {
        Point const to = Add(at, Scale(dir, speed * ARC_TICK));
        float const height = HeightAt(world, to);
        answer.wall = blocked(to) || height > feet + WALK_STEP_YARDS;
        if (answer.wall || walked > RUN_OFF_YARDS)
            return answer;
        edge = height < feet - WALK_STEP_YARDS;
        at = to;
        walked += speed * ARC_TICK;
        answer.seconds += ARC_TICK;
        feet = edge ? feet : height;
    }
    float top = feet;
    for (int tick = 0; tick < 2000; ++tick)
    {
        Point const to = Add(at, Scale(dir, speed * ARC_TICK));
        float const before = up;
        up = std::max(up - GRAVITY * ARC_TICK, -jw.fallSpeedMax);
        feet += 0.5f * (before + up) * ARC_TICK;
        top = std::max(top, feet);
        answer.seconds += ARC_TICK;
        float const height = HeightAt(world, to);
        if (blocked(to) || height > feet + STEP_UP_YARDS)
        {
            answer.wall = true;
            return answer;
        }
        at = to;
        if (height < feet)
            continue;
        float const fallen = top - height;
        std::uint8_t const floor = FloorAt(world, at);
        answer.lands = true;
        answer.floor = floor & (ask.goalId ? GOAL_FLOOR : MAIN_FLOOR) ? LandingFloor::Joined : LandingFloor::Apart;
        answer.damage =
            jw.fallSpeedMax < 1e9f || fallen < FALL_FREE_YARDS ? 0.0f : (0.018f * fallen - 0.2426f) / jw.health;
        answer.x = at.x;
        answer.y = at.y;
        answer.z = height;
        return answer;
    }
    return answer;
}

struct Jumped
{
    Decision decision;
    Point from;
    float fromZ = 0.0f;
    int step = 0;
    double homes = 0.0;  // a flight's: the yards from its homes to the landing, summed
};

// The last jump of a bot that does not flee, as this test has it
struct OwnJump
{
    bool known = false;
    double fromX = 0.0;
    double fromY = 0.0;
    double toX = 0.0;
    double toY = 0.0;
    std::array<double, RANKS_MAX> atFrom{};
    std::array<double, RANKS_MAX> atTo{};
};

// Where a flight's jumps have brought it farthest from its homes, as this test has it
struct OwnFlight
{
    bool known = false;
    double x = 0.0;
    double y = 0.0;
    double homes = 0.0;
};

struct JumpRun
{
    OwnJump last;
    OwnFlight fled;
    bool chose = false;  // the last step was a flight's whose walk's answer does not gain
    List list;
    Memory memory;
    std::uint32_t now = 1000;
    std::vector<Jumped> jumps;
    std::vector<Output> steps;  // every decision but the carried ones
    std::uint32_t arcsMost = 0;
    long arcs = 0;
};

// ---- What a jump is worth and which one is taken (INTERFACE.md §6, point 7), computed here on its own: in double,
// from the step's input and the world; of the rule's code only its numbers

struct Spot
{
    double x = 0.0;
    double y = 0.0;
};

double SpotYards(Spot a, Spot b) { return std::hypot(a.x - b.x, a.y - b.y); }

using Spots = std::array<Spot, INTERVALS + 1>;
using Sums = std::array<double, RANKS_MAX>;
constexpr double JUDGE_EPS = 5e-4;  // a comparison nearer its limit than this is not judged

// One range entry, the list's or a fresh creature's keep-out
struct Wish
{
    bool farther = false;
    bool whole = false;
    bool neutral = false;
    std::size_t rank = 0;
    double range = 0.0;
    std::size_t intervals = INTERVALS;
    Unit const* unit = nullptr;  // none: `at` is the place, else the offset from the unit
    Spot at;
};

Unit const* UnitOf(Input const& in, std::uint64_t id)
{
    for (std::size_t u = 0; u < in.unitCount; ++u)
        if (in.units[u].id == id)
            return &in.units[u];
    return nullptr;
}

Spot SpotOf(Wish const& wish) { return wish.unit ? Spot{wish.unit->x + wish.at.x, wish.unit->y + wish.at.y} : wish.at; }

Spot PlaceIn(Unit const& unit, double seconds)
{
    double const speed = unit.moving ? unit.allowedSpeed : 0.0;
    return {unit.x + std::cos(static_cast<double>(unit.moveAngle)) * speed * seconds,
            unit.y + std::sin(static_cast<double>(unit.moveAngle)) * speed * seconds};
}

// The predicted places: straight on, or closing on the bot, but for a within only where the unit comes now
Spots TrackOf(Wish const& wish, Spots const& bot)
{
    Spots track;
    track.fill(wish.at);
    if (!wish.unit)
        return track;
    Unit const& unit = *wish.unit;
    bool closes = unit.targetsBot && unit.allowedSpeed > 0.0f;
    if (closes && !wish.farther)
    {
        double const to = std::atan2(bot[0].y - unit.y, bot[0].x - unit.x);
        closes = unit.moving && std::cos(to - unit.moveAngle) > 0.5;
    }
    Spot at{unit.x, unit.y};
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        if (!closes)
            at = PlaceIn(unit, static_cast<double>(k) * INTERVAL_SECONDS);
        else if (k)
        {
            double const yards = SpotYards(at, bot[k]);
            double const step = std::min(static_cast<double>(unit.allowedSpeed) * INTERVAL_SECONDS,
                                         std::max(0.0, yards - unit.closesTo));
            if (yards > 0.0)
                at = {at.x + (bot[k].x - at.x) / yards * step, at.y + (bot[k].y - at.y) / yards * step};
        }
        track[k] = {at.x + wish.at.x, at.y + wish.at.y};
    }
    return track;
}

// The nearest two points moving evenly come to each other; `afterStart` leaves the start itself out
double Nearest(Spot a0, Spot a1, Spot b0, Spot b1, bool afterStart)
{
    Spot const from{a0.x - b0.x, a0.y - b0.y};
    Spot const by{a1.x - b1.x - from.x, a1.y - b1.y - from.y};
    double const square = by.x * by.x + by.y * by.y;
    double const t = square > 0.0 ? -(from.x * by.x + from.y * by.y) / square : 0.0;
    double const at = t > 0.0 && t < 1.0 ? t : t >= 1.0 || afterStart ? 1.0 : 0.0;
    return std::hypot(from.x + by.x * at, from.y + by.y * at);
}

// The track with its places at the interval's end in which a jump lands moved to the landing's moment
Spots UpTo(double landsAt, Spots track)
{
    std::size_t k = 1;
    while (k < INTERVALS && k * INTERVAL_SECONDS < landsAt)
        ++k;
    double const share = std::min(1.0, landsAt / INTERVAL_SECONDS - static_cast<double>(k - 1));
    track[k] = {track[k - 1].x + (track[k].x - track[k - 1].x) * share,
                track[k - 1].y + (track[k].y - track[k - 1].y) * share};
    return track;
}

double DepthIn(Wish const& wish, Spots const& track, Spots const& bot, std::size_t k)
{
    if (!wish.farther)
        return std::max(0.0, std::max(SpotYards(track[k - 1], bot[k - 1]), SpotYards(track[k], bot[k])) - wish.range);
    double const depth = wish.range - Nearest(track[k - 1], track[k], bot[k - 1], bot[k], true);
    return depth <= 0.0 ? 0.0 : wish.whole ? wish.range : depth;
}

double MeanDepth(Wish const& wish, Spots const& bot, std::size_t intervals, double landsAt = HORIZON_SECONDS)
{
    Spots const track = UpTo(landsAt, TrackOf(wish, bot));
    double sum = 0.0;
    for (std::size_t k = 1; k <= intervals; ++k)
        sum += DepthIn(wish, track, bot, k);
    return sum / static_cast<double>(intervals);
}

Spots WalkSpots(Bot const& bot, std::size_t candidate, std::size_t stop)
{
    double const angle = static_cast<double>(candidate) * 6.283185307179586 / static_cast<double>(DIRECTIONS);
    Spots spots;
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        double const yards = static_cast<double>(std::min(k, stop)) * INTERVAL_SECONDS * bot.speed;
        spots[k] = {bot.x + std::cos(angle) * yards, bot.y + std::sin(angle) * yards};
    }
    return spots;
}

Spot OnJump(Bot const& bot, ArcAnswer const& arc, double seconds)
{
    double const share = std::min(1.0, seconds / arc.seconds);
    return {bot.x + (arc.x - bot.x) * share, bot.y + (arc.y - bot.y) * share};
}

Spots JumpSpots(Bot const& bot, ArcAnswer const& arc)
{
    Spots spots;
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        spots[k] = OnJump(bot, arc, static_cast<double>(k) * INTERVAL_SECONDS);
    return spots;
}

std::size_t Touched(ArcAnswer const& arc)
{
    return std::clamp<std::size_t>(static_cast<std::size_t>(std::ceil(arc.seconds / INTERVAL_SECONDS)), 1, INTERVALS);
}

Sums StandingAt(std::vector<Wish> const& wishes, Spot at)
{
    Spots bot;
    bot.fill(at);
    Sums sums{};
    for (Wish const& wish : wishes)
        if (!wish.neutral)
            sums[wish.rank] += MeanDepth(wish, bot, wish.farther ? wish.intervals : INTERVALS);
    return sums;
}

// The sources' entries that measure a range
std::vector<Wish> StatedWishes(Input const& in, Prepared const& p)
{
    std::vector<Wish> wishes;
    for (std::size_t e = 0; e < in.entryCount; ++e)
    {
        Entry const& entry = in.entries[e];
        if (entry.kind != Kind::FartherThan && entry.kind != Kind::Within)
            continue;
        Wish wish;
        wish.farther = entry.kind == Kind::FartherThan;
        wish.whole = entry.whole;
        wish.rank = entry.rank;
        wish.range = entry.range;
        wish.intervals = entry.intervals;
        wish.at = {entry.x, entry.y};
        if (entry.anchor != Anchor::Point)
        {
            wish.unit = UnitOf(in, entry.unitId);
            if (!wish.unit)
                continue;
            double const c = std::cos(static_cast<double>(wish.unit->facing));
            double const s = std::sin(static_cast<double>(wish.unit->facing));
            wish.at =
                entry.anchor == Anchor::Unit ? Spot{} : Spot{c * entry.x - s * entry.y, s * entry.x + c * entry.y};
        }
        if (p.flees && !wish.farther)
        {
            Spot const to = SpotOf(wish);
            double const yards = SpotYards(to, {in.bot.x, in.bot.y});
            wish.neutral =
                yards < HOME_NEAR_YARDS || !GainsAlong(p, (to.x - in.bot.x) / yards, (to.y - in.bot.y) / yards);
        }
        wishes.push_back(wish);
    }
    return wishes;
}

bool IsFresh(Unit const& unit)
{
    return unit.side == Side::Enemy && unit.aggroReach > 0.0f && !unit.targetsBot && unit.state == UnitState::Free;
}

// The keep-outs of the fresh creatures that `threatens`, by the sources' overrides
template <typename Threatens>
void AddFresh(Input const& in, bool flees, std::vector<Wish>& wishes, Threatens const& threatens)
{
    for (std::size_t u = 0; u < in.unitCount; ++u)
    {
        Unit const& unit = in.units[u];
        if (!IsFresh(unit) || !threatens(unit))
            continue;
        bool dropped = false;
        int rank = -1;
        for (std::size_t e = 0; e < in.entryCount; ++e)
            if (in.entries[e].unitId == unit.id && in.entries[e].anchor == Anchor::Unit)
            {
                dropped = dropped || in.entries[e].kind == Kind::DefaultDrop;
                if (in.entries[e].kind == Kind::DefaultRank)
                    rank = rank < 0 ? in.entries[e].rank : std::min<int>(rank, in.entries[e].rank);
            }
        if (dropped && rank < 0)
            continue;
        Wish wish;
        wish.farther = true;
        wish.whole = flees && unit.attacksFromRange;
        wish.rank = rank < 0 ? in.defaultRank : static_cast<std::size_t>(rank);
        wish.range = unit.aggroReach + in.bot.petYards + (flees ? 0.0 : AGGRO_MARGIN_YARDS);
        wish.intervals = flees ? FLEE_INTERVALS : INTERVALS;
        wish.unit = &unit;
        wishes.push_back(wish);
    }
}

// The least height between a creature and a jump: at the bot's place, and where the way runs within `radius` of it; by
// samples of the straight way over the take-off to the landing
double HeightAlong(Unit const& unit, Bot const& bot, Spot takeOff, double takeOffZ, ArcAnswer const& arc, double radius)
{
    double best = std::fabs(unit.z - bot.z);
    constexpr int SAMPLES = 300;
    auto const piece = [&](Spot from, double fromZ, Spot to, double toZ)
    {
        for (int i = 0; i <= SAMPLES; ++i)
        {
            double const share = static_cast<double>(i) / SAMPLES;
            Spot const at{from.x + (to.x - from.x) * share, from.y + (to.y - from.y) * share};
            if (SpotYards(at, {unit.x, unit.y}) <= radius)
                best = std::min(best, std::fabs(unit.z - (fromZ + (toZ - fromZ) * share)));
        }
    };
    piece({bot.x, bot.y}, bot.z, takeOff, takeOffZ);
    piece(takeOff, takeOffZ, {arc.x, arc.y}, arc.z);
    return best;
}

// One direction the rule asked, its arcs in their order, and what this test makes of them
// The yards from a flight's homes to a place, summed
double HomeSum(Prepared const& p, Spot at)
{
    double sum = 0.0;
    for (std::size_t e = 0; e < p.listCount; ++e)
        if (p.entries[e].kind == Kind::AwayFrom)
            sum += SpotYards(at, {p.entries[e].x, p.entries[e].y});
    return sum;
}

struct AskedLeap
{
    std::size_t candidate = 0;
    std::vector<ArcAsk> asks;
    std::vector<ArcAnswer> arcs;
    int best = -1;     // the arc that is the direction's jump; -1: none counts
    bool sure = true;  // no comparison was too near its limit
    Sums breaks{};     // the jump's, by rank
    std::vector<Wish> wishes;
    bool gains = false;
};

double OwnTolerance(double best) { return std::max(0.001, std::min(0.25, best)); }

enum class Verdict : std::uint8_t
{
    No,
    Yes,
    Unsure
};

// §6, point 7's comparison: rank by rank, the jump better by the margin, or worse than the slack
bool OwnBetter(Sums const& jump, Sums const& standing, Sums const* walk, double cost, double onMargin, double onSlack)
{
    Sums const& other = walk ? *walk : standing;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
    {
        double const margin =
            standing[r] <= 0.001 + onMargin / 2.0 ? OwnTolerance(jump[r]) : std::max(OwnTolerance(jump[r]), cost);
        if (other[r] > jump[r] + margin + onMargin)
            return true;
        if (jump[r] > other[r] + (walk ? OwnTolerance(other[r]) : 0.001) + onSlack)
            return false;
    }
    return false;
}

Verdict IsBetter(Sums const& jump, Sums const& standing, Sums const* walk = nullptr, double cost = 0.0)
{
    int yes = 0;
    for (double const onMargin : {-JUDGE_EPS, JUDGE_EPS})
        for (double const onSlack : {-JUDGE_EPS, JUDGE_EPS})
            yes += OwnBetter(jump, standing, walk, cost, onMargin, onSlack) ? 1 : 0;
    return yes == 4 ? Verdict::Yes : yes ? Verdict::Unsure : Verdict::No;
}

// The walk's breaks after the jump's seconds, and what its best stop breaks at a rank it keeps or of a keep-out
Sums WalkSums(std::vector<Wish> const& wishes, Bot const& bot, std::size_t candidate, double seconds, Sums& best)
{
    double const angle = static_cast<double>(candidate) * 6.283185307179586 / static_cast<double>(DIRECTIONS);
    auto const at = [&](double time)
    { return Spot{bot.x + std::cos(angle) * bot.speed * time, bot.y + std::sin(angle) * bot.speed * time}; };
    best.fill(std::numeric_limits<double>::max());
    for (std::size_t stop = 1; stop <= STOPS; ++stop)
    {
        Sums sums{};
        for (Wish const& wish : wishes)
            if (!wish.neutral)
                sums[wish.rank] += MeanDepth(wish, WalkSpots(bot, candidate, wish.farther ? INTERVALS : stop),
                                             wish.farther ? wish.intervals : INTERVALS);
        for (std::size_t r = 0; r < RANKS_MAX; ++r)
            best[r] = std::min(best[r], sums[r]);
    }
    Sums walk = StandingAt(wishes, at(seconds));
    for (double time = INTERVAL_SECONDS; time < seconds; time += INTERVAL_SECONDS)
    {
        Sums const then = StandingAt(wishes, at(time));
        for (std::size_t r = 0; r < RANKS_MAX; ++r)
            walk[r] = std::min(walk[r], then[r]);
    }
    std::array<bool, RANKS_MAX> keepOut{};
    for (Wish const& wish : wishes)
        keepOut[wish.rank] = keepOut[wish.rank] || wish.farther;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
        if (best[r] <= 0.001 || keepOut[r])
            walk[r] = std::min(walk[r], best[r]);
    return walk;
}

// How deep a fleeing bot gets into the fresh creatures' radii, by time and height: over its flight, or over the first
// second of a walk on its own floor
Depths DepthsInTime(Input const& in, ArcAnswer const* arc, Spot takeOff, double takeOffZ, std::size_t candidate,
                    double margin = 0.0, std::uint64_t only = 0)
{
    Depths out;
    double const angle = static_cast<double>(candidate) * 6.283185307179586 / static_cast<double>(DIRECTIONS);
    double const seconds = arc ? arc->seconds : FLEE_SECONDS;
    double const runUp = arc ? SpotYards(takeOff, {in.bot.x, in.bot.y}) : 0.0;
    double const over = arc ? SpotYards(takeOff, {arc->x, arc->y}) : 0.0;
    for (std::size_t u = 0; u < in.unitCount; ++u)
    {
        Unit const& unit = in.units[u];
        if (!IsFresh(unit) || (only && unit.id != only))
            continue;
        double deepest = 0.0;
        constexpr int SAMPLES = 200;
        for (int i = 0; i <= SAMPLES; ++i)
        {
            double const time = seconds * i / SAMPLES;
            Spot at{in.bot.x + std::cos(angle) * in.bot.speed * time, in.bot.y + std::sin(angle) * in.bot.speed * time};
            double z = in.bot.z;
            if (arc)
            {
                at = OnJump(in.bot, *arc, time);
                double const yards = SpotYards(at, {in.bot.x, in.bot.y});
                z = yards <= runUp ? in.bot.z + (runUp > 0.0 ? (takeOffZ - in.bot.z) * yards / runUp : 0.0)
                                   : takeOffZ + (over > 0.0 ? (arc->z - takeOffZ) * (yards - runUp) / over : 0.0);
            }
            if (std::fabs(unit.z - z) <= unit.bandYards)
                deepest =
                    std::max(deepest, unit.aggroReach + margin + in.bot.petYards - SpotYards(at, PlaceIn(unit, time)));
        }
        if (deepest <= 0.0)
            continue;
        (unit.attacksFromRange ? out.caster : out.melee) += static_cast<float>(deepest);
        out.deepest = std::max(out.deepest, static_cast<float>(deepest));
        ++out.entered;
    }
    return out;
}

// What the searches judged and could not
struct JumpCount
{
    long steps = 0;
    long offered = 0;  // steps with a cut where jumps may be asked
    long asked = 0;
    long jumps = 0;
    long overWalk = 0;
    long noWay = 0;
    long unsure = 0;
    long clear = 0;  // jumps 14 judged, and 16
    long clip = 0;
    long moving = 0;   // jumps past a fresh creature that moves
    long returns = 0;  // jumps back to where an earlier one was ordered from, in worlds that stand still
};

JumpCount jumpCount;

// The arcs of one direction (3.2) and which of them counts (3.3)
void JudgeArcs(World const& world, Input const& in, AskedLeap& leap, float limit,
               std::vector<std::uint64_t> const& goals)
{
    float const angle = leap.asks[0].angle;
    float const stretch = in.bot.speed * ORDER_SECONDS;
    float const found = std::min(GroundOf(world, {in.bot.x, in.bot.y}, angle, stretch).reached, stretch);
    bool asks = leap.asks[0].takeOff == TakeOff::RunOff && leap.asks[0].runUp == found && leap.asks.size() >= 2 &&
                leap.asks[1].takeOff == TakeOff::Jump && leap.asks[1].runUp == found &&
                leap.asks.size() == (leap.arcs[1].wall && found > 0.0f ? 3u : 2u);
    if (leap.asks.size() == 3)
        asks = asks && leap.asks[2].takeOff == TakeOff::Jump &&
               std::fabs(leap.asks[2].runUp - std::max(0.0f, found - 2.0f)) < 1e-4f;
    Check(70, asks, "other arcs than a run-off, a jump, and one from before a wall");
    double highest = -std::numeric_limits<double>::max();
    std::vector<bool> counts;
    for (std::size_t i = 0; i < leap.asks.size(); ++i)
    {
        ArcAsk const& ask = leap.asks[i];
        ArcAnswer const& arc = leap.arcs[i];
        Check(70, ask.fall == limit, "an arc asked with another damage limit than the entries state");
        Check(70, std::find(goals.begin(), goals.end(), ask.goalId) != goals.end(),
              "an arc asked for another floor than its goal's");
        std::uint8_t const floor = ask.goalId ? GOAL_FLOOR : MAIN_FLOOR;
        counts.push_back(arc.lands && (FloorAt(world, {arc.x, arc.y}) & floor) && arc.damage <= limit &&
                         arc.seconds <= 3.0f);
        if (counts.back())
            highest = std::max<double>(highest, arc.z);
    }
    // The first to land of those no other lands more than a step above
    for (std::size_t i = 0; i < leap.asks.size(); ++i)
        if (counts[i] && highest - leap.arcs[i].z <= WALK_STEP_YARDS &&
            (leap.best < 0 || leap.arcs[i].seconds < leap.arcs[leap.best].seconds))
            leap.best = static_cast<int>(i);
}

Spot TakeOffSpot(Bot const& bot, ArcAsk const& ask)
{
    return {bot.x + std::cos(static_cast<double>(ask.angle)) * ask.runUp,
            bot.y + std::sin(static_cast<double>(ask.angle)) * ask.runUp};
}

// The jump's breaks (3.4) by its own list
void JudgeBreaks(World const& world, Input const& in, bool flees, std::vector<Wish> const& stated, AskedLeap& leap)
{
    ArcAsk const& ask = leap.asks[static_cast<std::size_t>(leap.best)];
    ArcAnswer const& arc = leap.arcs[static_cast<std::size_t>(leap.best)];
    Spot const takeOff = TakeOffSpot(in.bot, ask);
    double const takeOffZ = HeightAt(world, {static_cast<float>(takeOff.x), static_cast<float>(takeOff.y)});
    leap.wishes = stated;
    AddFresh(
        in, flees, leap.wishes,
        [&](Unit const& unit)
        {
            double const walked = unit.moving ? unit.allowedSpeed * HORIZON_SECONDS : 0.0;
            double const radius = unit.aggroReach + AGGRO_MARGIN_YARDS + in.bot.petYards + walked;
            bool const loose = HeightAlong(unit, in.bot, takeOff, takeOffZ, arc, radius + 0.1) <= unit.bandYards + 0.1;
            bool const tight = HeightAlong(unit, in.bot, takeOff, takeOffZ, arc, radius - 0.1) <= unit.bandYards - 0.1;
            leap.sure = leap.sure && loose == tight;
            return loose;
        });
    leap.breaks = StandingAt(leap.wishes, {arc.x, arc.y});
    Spots const track = JumpSpots(in.bot, arc);
    for (Wish const& wish : leap.wishes)
        if (wish.farther)
        {
            double const mean = MeanDepth(wish, track, Touched(arc), arc.seconds);
            leap.breaks[wish.rank] += wish.whole && mean > 0.0 ? wish.range : mean;
        }
}

// Invariants 2, 3, 9, 13, 14, 16, 17, 69 and 70 at a step with jumps on offer. `walks` is the rule without them, `cuts`
// the directions the ground cut, in the order they were asked
void CheckJump(World const& world, Input const& in, Output const& out, Output const& walks,
               std::vector<std::size_t> const& cuts, std::vector<AskedLeap>& asked, JumpRun& run)
{
    OwnJump& last = run.last;
    Prepared const& p = out.prepared;
    Decision const& d = out.decision;
    Decision const& w = walks.decision;
    bool const flees = p.flees;
    bool const noWay = walks.report.state == State::NoWay;
    bool const jumps = d.move == Move::Jump;
    Spot const from{in.bot.x, in.bot.y};
    ++jumpCount.steps;
    jumpCount.offered += cuts.empty() ? 0 : 1;
    jumpCount.asked += asked.empty() ? 0 : 1;
    jumpCount.jumps += jumps ? 1 : 0;
    jumpCount.overWalk += jumps && w.move == Move::Go ? 1 : 0;
    jumpCount.noWay += noWay ? 1 : 0;
    OwnJump const before = last;
    if (flees || !in.entryCount)
        last = {};
    OwnFlight const fled = run.fled;
    if (!flees || !in.entryCount)
        run.fled = {};
    run.chose = false;
    if (!p.canMove)
        return;

    std::vector<Wish> const stated = StatedWishes(in, p);
    std::vector<Wish> wishes = stated;
    AddFresh(in, flees, wishes, [](Unit const& unit) { return unit.heightToBot <= unit.bandYards; });
    Sums const standing = StandingAt(wishes, from);
    bool const holds = std::all_of(standing.begin(), standing.end(), [](double sum) { return sum < 5e-4; });
    if (holds && !flees)
        Check(3, asked.empty() && !jumps, "an arc asked, or a jump, though standing keeps all");

    // Which directions are asked (3.1): cut ones, in the order of the picks, a flight's that gain; the held one first
    bool const quiet =
        out.committed || in.jumps == Jumps::Never || (in.jumps == Jumps::NoWay && !noWay) ||
        std::any_of(in.entries, in.entries + in.entryCount, [](Entry const& entry) { return entry.way; });
    std::vector<std::size_t> order;
    if (!quiet)
        for (std::size_t const c : cuts)
            if (noWay || !flees || GainsOn(p, c))
                order.push_back(c);
    if (asked.size() && !order.empty() && asked[0].candidate == in.memory.lastDirection)
    {
        auto const held = std::find(order.begin(), order.end(), asked[0].candidate);
        if (held != order.end())
            std::rotate(order.begin(), held, held + 1);
    }
    bool inOrder = asked.size() <= order.size();
    for (std::size_t i = 0; i < asked.size() && inOrder; ++i)
        inOrder = asked[i].candidate == order[i];
    Check(out.committed     ? 65
          : flees && !noWay ? 17
                            : 68,
          inOrder, "a direction asked that is not next of the cut ones, or where none is to be asked");

    // The limit and the floor (3.3)
    float limit = -1.0f;
    int limitRank = 1000;
    double broken = 1000.0;
    std::vector<std::uint64_t> goals;
    for (std::size_t e = 0; e < in.entryCount; ++e)
    {
        Entry const& entry = in.entries[e];
        if (entry.fall >= 0.0f && flees && entry.kind == Kind::AwayFrom)
            limit = std::max(limit, entry.fall);
        if (entry.fall >= 0.0f && !flees && entry.rank <= limitRank)
        {
            limit = entry.rank < limitRank ? entry.fall : std::min(limit, entry.fall);
            limitRank = entry.rank;
        }
    }
    limit = limit < 0.0f ? 0.15f : limit;
    for (Wish const& wish : stated)
        if (!flees && !wish.farther && wish.unit && wish.rank <= broken &&
            SpotYards(SpotOf(wish), from) > wish.range + 0.001)
        {
            if (wish.rank < broken)
                goals.clear();
            broken = static_cast<double>(wish.rank);
            goals.push_back(wish.unit->id);
        }
    if (goals.empty())
        goals.push_back(0);

    bool const walksOn = w.move == Move::Go;
    bool const chooses = flees && !(walksOn && GainsOn(p, w.candidate));
    run.chose = chooses;
    double const homesThere = HomeSum(p, {fled.x, fled.y});
    double const homesMoved = std::fabs(homesThere - fled.homes);
    int wanted = -1;  // of `asked`, the one that is to be taken
    bool sure = true;
    std::vector<std::size_t> found;
    Sums best{};
    for (std::size_t i = 0; i < asked.size(); ++i)
    {
        AskedLeap& leap = asked[i];
        leap.gains = flees && GainsOn(p, leap.candidate);
        JudgeArcs(world, in, leap, limit, goals);
        if (leap.best < 0)
            continue;
        JudgeBreaks(world, in, flees, stated, leap);
        ArcAnswer const& arc = leap.arcs[static_cast<std::size_t>(leap.best)];
        if (chooses)
        {
            // One that gains must bring it farther than its jumps before, or a home must have moved
            double const farther = HomeSum(p, {arc.x, arc.y}) - homesThere;
            bool const mayGain = !fled.known || homesMoved > 1.0 || farther > 1.0;
            if (leap.gains ? mayGain : !in.memory.leapt)
                found.push_back(i);
            sure = sure && leap.sure &&
                   (!leap.gains || !fled.known ||
                    (std::fabs(homesMoved - 1.0) > JUDGE_EPS && std::fabs(farther - 1.0) > JUDGE_EPS));
            continue;
        }
        Verdict worth = flees ? Verdict::Yes : IsBetter(leap.breaks, standing);
        if (walksOn && worth != Verdict::No)
        {
            Sums const walk = WalkSums(wishes, in.bot, w.candidate, arc.seconds, best);
            double const cost = 2.0 * (1.0 + (limit > 0.0f ? arc.damage / limit : 0.0));
            Verdict const over = IsBetter(leap.breaks, standing, &walk, cost);
            worth = over == Verdict::Yes ? worth : over;
        }
        if (!flees && worth != Verdict::No && before.known)
        {
            // Back to where the last jump came from only for news at one of its two places
            double const yards = SpotYards({arc.x, arc.y}, {before.fromX, before.fromY});
            double news = 0.0;
            Sums const atFrom = StandingAt(leap.wishes, {before.fromX, before.fromY});
            Sums const atTo = StandingAt(leap.wishes, {before.toX, before.toY});
            for (std::size_t r = 0; r < RANKS_MAX; ++r)
                news = std::max({news, std::fabs(atFrom[r] - before.atFrom[r]), std::fabs(atTo[r] - before.atTo[r])});
            if (yards <= 2.0 && news <= 1.0)
                worth = Verdict::No;
            if ((yards <= 2.0 + JUDGE_EPS && news <= 1.0 + JUDGE_EPS) &&
                (yards > 2.0 - JUDGE_EPS || news > 1.0 - JUDGE_EPS))
                worth = Verdict::Unsure;
        }
        if (wanted < 0 && worth == Verdict::Yes && sure && leap.sure)
            wanted = static_cast<int>(i);
        sure = sure && leap.sure && worth != Verdict::Unsure;
        if (wanted >= 0)
            break;
    }
    bool const all = asked.size() == std::min<std::size_t>(order.size(), noWay ? DIRECTIONS : 3);
    std::size_t taken = 0;
    while (jumps && taken < asked.size() && asked[taken].candidate != d.candidate)
        ++taken;
    if (jumps && taken == asked.size())
        return;  // invariants 1 and 68 say so
    if (jumps)
    {
        AskedLeap const& leap = asked[taken];
        Check(70,
              leap.best >= 0 && d.takeOff == leap.asks[static_cast<std::size_t>(leap.best)].takeOff &&
                  d.yards == leap.asks[static_cast<std::size_t>(leap.best)].runUp,
              "a jump that does not count, or not the one of its direction");
        if (leap.best < 0)
            return;
        if (flees)
            Check(17, leap.gains || noWay, "a jump against the filter beside a way");
    }
    if (!sure)
        ++jumpCount.unsure;
    else if (!chooses)
    {
        Check(69, jumps ? wanted == static_cast<int>(taken) : wanted < 0,
              jumps ? "a jump that is not worth it, or not the first that is" : "a jump that is worth it is not taken");
        Check(68, jumps || all, "no jump taken before every direction was asked that may be");
    }
    else
    {
        Check(13, jumps == !found.empty() && all, "a flight has a jump that counts and says no way, or asked too few");
        bool const gaining = std::any_of(found.begin(), found.end(), [&](std::size_t i) { return asked[i].gains; });
        std::vector<std::size_t> may;     // may be left by the narrowing
        std::vector<std::size_t> surely;  // are left by it
        for (std::size_t const i : found)
            if (asked[i].gains == gaining)
                may.push_back(i);
        surely = may;
        for (std::size_t r = 0; r < RANKS_MAX && !surely.empty(); ++r)
        {
            auto const least = [&](std::vector<std::size_t> const& of)
            {
                double value = std::numeric_limits<double>::max();
                for (std::size_t const i : of)
                    value = std::min(value, asked[i].breaks[r]);
                return value + OwnTolerance(value);
            };
            double const low = least(may) - JUDGE_EPS;
            double const high = least(surely) + JUDGE_EPS;
            std::erase_if(may, [&](std::size_t i) { return asked[i].breaks[r] > high; });
            std::erase_if(surely, [&](std::size_t i) { return asked[i].breaks[r] > low; });
        }
        if (jumps)
            Check(14, std::find(may.begin(), may.end(), taken) != may.end(),
                  "of the jumps asked in a flight one that enters more, or goes against the filter");
    }
    if (!jumps)
        return;

    AskedLeap const& leap = asked[taken];
    ArcAnswer const& arc = leap.arcs[static_cast<std::size_t>(leap.best)];
    ArcAsk const& ask = leap.asks[static_cast<std::size_t>(leap.best)];
    Spot const takeOff = TakeOffSpot(in.bot, ask);
    double const takeOffZ = HeightAt(world, {static_cast<float>(takeOff.x), static_cast<float>(takeOff.y)});
    double const homes = HomeSum(p, {arc.x, arc.y});
    if (flees && (!fled.known || homesMoved > 1.0 || homes > homesThere))
        run.fled = {true, arc.x, arc.y, homes};
    if (!flees)
        last = {
            true, from.x, from.y, arc.x, arc.y, StandingAt(leap.wishes, from), StandingAt(leap.wishes, {arc.x, arc.y})};
    // 2: down to the rank that decides, the jump keeps what the answer keeps
    Sums walk = standing;
    best = standing;
    if (walksOn)
        walk = WalkSums(wishes, in.bot, w.candidate, arc.seconds, best);
    std::size_t decides = RANKS_MAX;
    if (!chooses && leap.sure)
    {
        double const cost = walksOn ? 2.0 * (1.0 + (limit > 0.0f ? arc.damage / limit : 0.0)) : 0.0;
        bool keeps = true;
        for (std::size_t r = 0; r < RANKS_MAX && decides == RANKS_MAX; ++r)
        {
            double const tolerance = OwnTolerance(leap.breaks[r]);
            if (walk[r] > leap.breaks[r] + (standing[r] <= 0.0015 ? tolerance : std::max(tolerance, cost)) - JUDGE_EPS)
                decides = r;
            else
                keeps = keeps && (best[r] > 0.001 || leap.breaks[r] <= 0.002 + JUDGE_EPS);
        }
        Check(2, keeps, "a jump breaks a rank the walk keeps, above the one that decides for it");
    }
    // 14 and 16, by time and height
    if (flees && !chooses && leap.sure && decides >= in.defaultRank)
    {
        Depths const walked = DepthsInTime(in, nullptr, {}, 0.0, w.candidate);
        Depths const flown = DepthsInTime(in, &arc, takeOff, takeOffZ, d.candidate);
        jumpCount.clear += walked.entered ? 0 : 1;
        if (!walked.entered)
            Check(14, flown.deepest <= ENTERED_YARDS, "a jump enters a radius where the walk enters none");
        if (walked.caster <= 0.0f && walked.melee <= CLIP_YARDS)
        {
            jumpCount.clip += walked.entered ? 1 : 0;
            Check(16, flown.caster <= ENTERED_YARDS, "a jump enters a caster's radius where the walk clips none");
        }
    }
    for (std::size_t u = 0; u < in.unitCount; ++u)
        if (IsFresh(in.units[u]) && in.units[u].moving)
        {
            ++jumpCount.moving;
            break;
        }
    // 9: the fresh creatures its flight enters, and the entries on its track
    if (leap.sure)
    {
        std::size_t may = 0;
        bool named = true;
        Spots const track = JumpSpots(in.bot, arc);
        for (std::size_t i = stated.size(); i < leap.wishes.size(); ++i)
        {
            Wish const& wish = leap.wishes[i];
            Spots const its = UpTo(arc.seconds, TrackOf(wish, track));
            double nearest = std::numeric_limits<double>::max();
            for (std::size_t k = 1; k <= Touched(arc); ++k)
                nearest = std::min(nearest, Nearest(its[k - 1], its[k], track[k - 1], track[k], false));
            double const depth = wish.range - nearest;
            bool said = false;
            for (std::size_t n = 0; n < out.report.enteredCount; ++n)
                said = said || out.report.entered[n].id == wish.unit->id;
            may += depth > 0.001 - JUDGE_EPS ? 1 : 0;
            named = named && (said ? depth > 0.001 - JUDGE_EPS : depth <= 0.001 + JUDGE_EPS || may > ENTERED_MAX);
        }
        Check(9, named && out.report.enteredCount <= may, "a creature the flight enters is not named, or another is");
        for (std::size_t u = 0; u < in.unitCount; ++u)
        {
            Unit const& unit = in.units[u];
            bool const own = std::any_of(in.entries, in.entries + in.entryCount,
                                         [&](Entry const& entry) { return entry.kind == Kind::DefaultDrop; });
            double const margin = flees ? 0.0 : AGGRO_MARGIN_YARDS;
            if (!IsFresh(unit) || own || out.report.enteredCount == ENTERED_MAX)
                continue;
            bool said = false;
            for (std::size_t n = 0; n < out.report.enteredCount; ++n)
                said = said || out.report.entered[n].id == unit.id;
            Check(9, said || DepthsInTime(in, &arc, takeOff, takeOffZ, 0, margin, unit.id).deepest <= ENTERED_YARDS,
                  "a creature that the flight meets, at its place and height then, is not named");
        }
        bool told = true;
        std::size_t measured = 0;
        for (std::size_t e = 0; e < in.entryCount; ++e)
        {
            EntryState const state = out.report.entries[e].state;
            if (state == EntryState::Override || state == EntryState::NoAnchor)
                continue;
            Wish const& wish = stated[measured++];
            Spots const its = TrackOf(wish, track);
            double deepest = 0.0;
            for (std::size_t k = 1; k <= INTERVALS; ++k)
                deepest = std::max(
                    deepest, wish.farther ? wish.range - Nearest(its[k - 1], its[k], track[k - 1], track[k], false)
                                          : DepthIn(wish, its, track, k));
            told = told && (state == EntryState::Broken || std::fabs(deepest - 0.001) < JUDGE_EPS ||
                            (state == EntryState::BreaksIn) == (deepest > 0.001));
        }
        Check(9, told, "an entry's report is not that of the jump's track");
    }
    CheckReport(out);
}

// The input of a world as it stands
Input JumpInput(JumpWorld& jw, JumpRun const& run, std::array<Unit, UNITS_MAX>& units)
{
    World& world = jw.world;
    world.bot.z = HeightAt(world, {world.bot.x, world.bot.y});
    for (std::size_t u = 0; u < world.bodies.size(); ++u)
    {
        units[u] = world.bodies[u].unit;
        units[u].z = jw.onFloor ? HeightAt(world, {units[u].x, units[u].y}) : units[u].z;
        units[u].bandYards = jw.band;
        units[u].heightToBot = std::fabs(units[u].z - world.bot.z);
    }
    Input in;
    in.bot = world.bot;
    in.units = units.data();
    in.unitCount = world.bodies.size();
    in.entries = run.list.entries.data();
    in.entryCount = run.list.count;
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.dangerRank = RankOf(Rank::FightDanger);
    in.commitMs = playCommitMs;
    in.memory = run.memory;
    in.nowMs = run.now;
    in.jumps = jw.jumps;
    return in;
}

// The decision of a world as it stands, with the checks every step with jumps on offer must pass
Output JumpDecide(JumpWorld& jw, JumpRun& run)
{
    World& world = jw.world;
    Lapse(run.list, run.now);
    std::array<Unit, UNITS_MAX> units{};
    Input const in = JumpInput(jw, run, units);
    Point const from{world.bot.x, world.bot.y};

    std::array<std::size_t, DIRECTIONS * 2> cuts{};
    std::size_t cutCount = 0;
    auto const ground = [&](float angle, float yards)
    {
        GroundAnswer const answer = GroundOf(world, from, angle, yards);
        if (answer.status == Ground::Floor && !Passes(answer, yards) && yards == in.bot.speed * ORDER_SECONDS &&
            cutCount < cuts.size())
            cuts[cutCount++] = NearestDirection(angle);
        return answer;
    };
    std::array<ArcAsk, DIRECTIONS * JUMP_ARCS + 1> asked{};
    std::array<ArcAnswer, DIRECTIONS * JUMP_ARCS + 1> flown{};
    std::size_t arcs = 0;
    auto const arc = [&](ArcAsk const& ask)
    {
        std::size_t const i = std::min(arcs++, asked.size() - 1);
        asked[i] = ask;
        flown[i] = ArcOf(jw, ask);
        return flown[i];
    };
    std::size_t const before = allocations;
    Output const out = Decide(in, ground, arc);
    std::size_t const allocated = allocations - before;
    std::size_t const flownNow = arcs;
    std::vector<std::size_t> const cut(cuts.begin(), cuts.begin() + cutCount);
    std::vector<AskedLeap> leaps;
    for (std::size_t i = 0; i < std::min(flownNow, asked.size()); ++i)
    {
        std::size_t const candidate = NearestDirection(asked[i].angle);
        if (leaps.empty() || leaps.back().candidate != candidate)
        {
            leaps.emplace_back();
            leaps.back().candidate = candidate;
        }
        leaps.back().asks.push_back(asked[i]);
        leaps.back().arcs.push_back(flown[i]);
    }
    Output const twin = Decide(in, ground, arc);
    Output const walks = Decide(in, ground);

    Decision const& d = out.decision;
    bool const last = walks.report.state == State::NoWay;
    Check(10,
          allocated == 0 && flownNow == out.flown && leaps.size() == out.arcs &&
              out.arcs <= (last ? DIRECTIONS : JUMP_DIRECTIONS_MAX) && out.flown <= out.arcs * JUMP_ARCS,
          "a step allocated, or asked for more jumps than it may");
    Check(11, SameOutput(out, twin) && out.flown == twin.flown, "the same inputs gave another jump");
    Check(67,
          (d.move == Move::Jump || SameOutput(out, walks)) && out.groundTests == walks.groundTests &&
              out.refused == walks.refused,
          "jumps on offer changed a decision that is no jump, or its ground tests");
    if (d.move == Move::Jump)
    {
        bool found = false;
        for (std::size_t i = 0; i < std::min<std::size_t>(flownNow, asked.size()) && !found; ++i)
            found = asked[i].angle == d.angle && asked[i].runUp == d.yards && asked[i].takeOff == d.takeOff &&
                    flown[i].lands && flown[i].x == d.endX && flown[i].y == d.endY && flown[i].z == d.endZ &&
                    flown[i].seconds == d.seconds && flown[i].damage == d.damage;
        Check(1, found, "a jump whose arc was not asked, or does not land");
        Check(68,
              std::find(cut.begin(), cut.end(), d.candidate) != cut.end() && jw.jumps != Jumps::Never &&
                  (jw.jumps == Jumps::Any || last),
              "a jump where none is offered, or over no cut");
        Check(65, out.memory.lastDirection == NO_DIRECTION && !out.committed, "a jump left a heading to keep");
        Check(4, MoveOf(d) == NO_MOVE_YET, "a jump counts as a walk of its direction");
    }
    else
        Check(68, jw.jumps != Jumps::Never || !out.flown, "an arc asked where no jump is offered");
    CheckJump(world, in, out, walks, cut, leaps, run);
    // 18 (a): the same jump without the withins that draw nowhere
    if (out.prepared.flees && !leaps.empty())
    {
        std::array<Entry, LIST_MAX> drawn{};
        std::size_t count = 0;
        for (std::size_t e = 0; e < in.entryCount; ++e)
            if (in.entries[e].kind != Kind::Within || !out.prepared.neutral[e])
                drawn[count++] = in.entries[e];
        Input alone = in;
        alone.entries = drawn.data();
        alone.entryCount = count;
        Output const other = Decide(alone, ground, arc);
        Check(18, other.decision.move == d.move && other.decision.candidate == d.candidate,
              "a within whose point lies on no gaining heading changed the choice of a jump");
    }
    return out;
}

// Invariant 71 at a jump about to be taken, of a bot that does not flee in a world that stands still: it lands at a
// place an earlier jump was ordered from only where that is the better one, each place with the keep-outs seen there
void CheckNoReturn(JumpWorld& jw, JumpRun const& run, Decision const& d)
{
    std::array<Unit, UNITS_MAX> units{};
    Input const in = JumpInput(jw, run, units);
    Prepared const none{};
    auto const sums = [&](Spot at, double z)
    {
        std::vector<Wish> wishes = StatedWishes(in, none);
        AddFresh(in, false, wishes, [&](Unit const& unit) { return std::fabs(unit.z - z) <= unit.bandYards; });
        return StandingAt(wishes, at);
    };
    for (Jumped const& before : run.jumps)
        if (SpotYards({d.endX, d.endY}, {before.from.x, before.from.y}) < 0.5)
        {
            ++jumpCount.returns;
            Check(71,
                  IsBetter(sums({d.endX, d.endY}, d.endZ), sums({before.from.x, before.from.y}, before.fromZ)) !=
                      Verdict::No,
                  "a jump back to a place an earlier one was ordered from, and no better than that");
        }
}

void Land(World& world, Decision const& d)
{
    world.bot.x = d.endX;
    world.bot.y = d.endY;
    world.bot.facing = d.angle;
}

// Plays the world; a jump carries the bot until it lands
JumpRun PlayJumps(JumpWorld& jw, int steps, int jumpsMost = 100)
{
    JumpRun run;
    World& world = jw.world;
    Decision flight;
    std::uint32_t leftAt = 0;
    std::uint32_t landsAt = 0;
    int against = 0;
    for (int step = 0; step < steps; ++step)
    {
        currentStep = step;
        PlayScript(world, jw.script, run.list, run.now, step);
        if (world.bot.carried && run.now >= landsAt)
        {
            world.bot.carried = false;
            Land(world, flight);
            if (static_cast<int>(run.jumps.size()) >= jumpsMost)
                break;
        }
        else if (world.bot.carried)
        {
            Jumped const& jump = run.jumps.back();
            Point const way = Sub(Point{flight.endX, flight.endY}, jump.from);
            Point const at =
                Add(jump.from, Scale(way, static_cast<float>(run.now - leftAt) / 1000.0f / flight.seconds));
            world.bot.x = at.x;
            world.bot.y = at.y;
        }
        Output const out = JumpDecide(jw, run);
        run.memory = out.memory;
        run.arcsMost = std::max(run.arcsMost, out.arcs);
        run.arcs += out.arcs;
        Decision const& d = out.decision;
        if (world.bot.carried)
            Check(39,
                  d.move == Move::None && !out.flown &&
                      out.report.state == (run.list.count ? State::Carried : State::Inactive),
                  "a bot in the air got an order, or asked for an arc");
        else
            run.steps.push_back(out);
        if (Traced())
            std::printf(
                "step %d (%.2f, %.2f, %.2f) move %d cand %d yards %.2f to (%.2f, %.2f, %.2f) %s T %.2f damage "
                "%.3f state %d arcs %u/%u\n",
                step, world.bot.x, world.bot.y, world.bot.z, static_cast<int>(d.move), d.candidate, d.yards, d.endX,
                d.endY, d.endZ, d.takeOff == TakeOff::Jump ? "jump" : "run-off", d.seconds, d.damage,
                static_cast<int>(out.report.state), out.arcs, out.flown);
        if (d.move == Move::Go)
        {
            Point const to = Add(Point{world.bot.x, world.bot.y},
                                 Scale(Direction(d.candidate), std::min(world.bot.speed * STEP_SECONDS, d.yards)));
            world.bot.x = to.x;
            world.bot.y = to.y;
            world.bot.facing = d.angle;
        }
        if (d.move == Move::Jump)
        {
            double const homes = HomeSum(out.prepared, {d.endX, d.endY});
            if (out.prepared.flees && world.isStatic && run.chose && GainsOn(out.prepared, d.candidate))
                for (Jumped const& before : run.jumps)
                    Check(71,
                          std::fabs(HomeSum(out.prepared, {before.decision.endX, before.decision.endY}) -
                                    before.homes) > JUDGE_EPS ||
                              homes > before.homes + 1.0 - JUDGE_EPS,
                          "a flight with no walk that gains jumps to where its jumps have been");
            run.jumps.push_back({d, {world.bot.x, world.bot.y}, world.bot.z, step, homes});
            if (out.prepared.flees)
            {
                against += GainsOn(out.prepared, d.candidate) ? 0 : 1;
                Check(71, against <= 1, "a second jump against the filter in one flight");
            }
            else if (world.isStatic)
                CheckNoReturn(jw, run, d);
            flight = d;
            leftAt = run.now;
            landsAt = run.now + static_cast<std::uint32_t>(d.seconds * 1000.0f);
            world.bot.carried = true;
        }
        MoveBodies(world);
        run.now += STEP_MS;
    }
    currentStep = -1;
    return run;
}

// The same world mirrored, then turned by some directions: none of them is special
void Turn(JumpWorld& jw, bool mirrored, std::size_t steps)
{
    jw.turned = mirrored || steps;
    float const c = DirectionCos(steps);
    float const s = DirectionCos(steps + 18);
    auto const turnAngle = [&](float angle) { return (mirrored ? -angle : angle) + DirectionAngle(steps); };
    auto const turn = [&](float& x, float& y)
    {
        Point const at{x, mirrored ? -y : y};
        x = c * at.x - s * at.y;
        y = s * at.x + c * at.y;
    };
    World& world = jw.world;
    turn(world.bot.x, world.bot.y);
    world.bot.facing = turnAngle(world.bot.facing);
    turn(world.place.x, world.place.y);
    world.unknownFrom = turnAngle(mirrored ? world.unknownFrom + world.unknownWidth : world.unknownFrom);
    for (Body& body : world.bodies)
    {
        turn(body.unit.x, body.unit.y);
        turn(body.unit.lastX, body.unit.lastY);
        turn(body.unit.homeX, body.unit.homeY);
        body.unit.moveAngle = turnAngle(body.unit.moveAngle);
        body.unit.facing = turnAngle(body.unit.facing);
    }
    for (Wall& wall : world.walls)
    {
        turn(wall.a.x, wall.a.y);
        turn(wall.b.x, wall.b.y);
    }
    for (Slab& slab : world.slabs)
    {
        turn(slab.at.x, slab.at.y);
        slab.angle = turnAngle(slab.angle);
    }
    for (Entry& entry : jw.script.walk)
        if (entry.anchor == Anchor::Point)
            turn(entry.x, entry.y);
}

Slab Box(float fromX, float toX, float fromY, float toY, float top, std::uint8_t floor)
{
    return {{(fromX + toX) / 2.0f, (fromY + toY) / 2.0f}, (toX - fromX) / 2.0f, (toY - fromY) / 2.0f, 0.0f, top, floor};
}

constexpr float FAR = 200.0f;
constexpr std::uint8_t BOTH = MAIN_FLOOR | GOAL_FLOOR;

// A bot on a flat floor that is all one, its target `yards` ahead: a standing enemy it wants within 5 yd of
JumpWorld JumpGoal(float yards)
{
    JumpWorld jw;
    jw.world.bot.speed = 7.0f;
    Body target = Enemy(1, {yards, 0.0f});
    target.unit.allowedSpeed = 0.0f;
    jw.world.bodies.push_back(target);
    jw.script.walk.push_back(UnitEntry(1, Kind::Within, 5.0f, Rank::FightReach));
    return jw;
}

// A trench across the bot's way, or a drop with no far side
Slab Trench(float from, float width, float top, std::uint8_t floor)
{
    return Box(from, from + width, -FAR, FAR, top, floor);
}

float GoalYards(JumpWorld const& jw)
{
    Unit const& goal = jw.world.bodies[0].unit;
    return Length(Sub(Point{goal.x, goal.y}, Point{jw.world.bot.x, jw.world.bot.y}));
}

// Walls beside the bot's way and behind it
void Corridor(JumpWorld& jw, float half)
{
    jw.world.walls.push_back({{-1.5f, -half}, {FAR, -half}});
    jw.world.walls.push_back({{-1.5f, half}, {FAR, half}});
    jw.world.walls.push_back({{-1.5f, -half}, {-1.5f, half}});
}

// Each case as built, mirrored, and both turned by 75 degrees
template <typename Make, typename Expect>
void JumpCase(char const* name, Make const& make, Expect const& expect)
{
    currentCase = name;
    for (bool const mirrored : {false, true})
        for (std::size_t const steps : {std::size_t{0}, std::size_t{5}})
        {
            JumpWorld jw = make();
            Turn(jw, mirrored, steps);
            expect(jw);
        }
}

// Over a trench 4 yd wide to the target beyond it: one jump, from its edge
void CaseJumpGap()
{
    JumpCase(
        "jump-gap",
        []
        {
            JumpWorld jw = JumpGoal(30.0f);
            jw.world.slabs.push_back(Trench(10.0f, 4.0f, -30.0f, APART));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(0, run.jumps.size() == 1 && run.jumps[0].decision.takeOff == TakeOff::Jump,
                  "jump-gap: one jump over the trench");
            Check(67, GoalYards(jw) <= 5.05f, "jump-gap: the goal is reached");
            Check(68, run.jumps.size() == 1 && run.jumps[0].decision.damage == 0.0f, "jump-gap: over its cut");
        });
    // A trench a run-off would land in first, from where a walk leads on: over it all the same, for the far side is
    // higher than a step
    JumpCase(
        "jump-trench",
        []
        {
            JumpWorld jw = JumpGoal(30.0f);
            jw.world.slabs.push_back(Trench(10.0f, 4.0f, -2.0f, BOTH));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(70,
                  run.jumps.size() == 1 && run.jumps[0].decision.takeOff == TakeOff::Jump &&
                      run.jumps[0].decision.endZ == 0.0f && GoalYards(jw) <= 5.05f,
                  "jump-trench: over the trench, not into it");
        });
    JumpCase(
        "jump-ledge",
        []
        {
            JumpWorld jw = JumpGoal(30.0f);
            jw.world.slabs.push_back(Trench(8.0f, FAR, -5.0f, BOTH));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(0,
                  run.jumps.size() == 1 && run.jumps[0].decision.takeOff == TakeOff::RunOff && GoalYards(jw) <= 5.05f,
                  "jump-ledge: a run-off lands first");
        });
}

// A crate 1.3 yd high: across a corridor it is jumped from 2 yd before it; in the open a small detour wins
void CaseJumpCrate()
{
    JumpCase(
        "jump-crate",
        []
        {
            JumpWorld jw = JumpGoal(25.0f);
            jw.world.walls.push_back({{-3.0f, -2.0f}, {40.0f, -2.0f}});
            jw.world.walls.push_back({{-3.0f, 2.0f}, {40.0f, 2.0f}});
            jw.world.slabs.push_back(Box(8.0f, 10.0f, -2.0f, 2.0f, 1.3f, BOTH));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(0,
                  !run.jumps.empty() && run.jumps.size() <= 2 && run.jumps[0].decision.takeOff == TakeOff::Jump &&
                      GoalYards(jw) <= 5.05f,
                  "jump-crate: onto it or over it");
        });
    for (bool const wide : {false, true})
        JumpCase(
            "jump-detour",
            [wide]
            {
                JumpWorld jw = JumpGoal(12.0f);
                float const half = wide ? 2.2f : 1.2f;
                jw.world.slabs.push_back(Box(2.8f, 4.0f, -half, half, 1.3f, BOTH));
                return jw;
            },
            [wide](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 1);
                Decision const& d = run.steps[0].decision;
                Check(69, run.arcs > 0 && d.move == (wide ? Move::Jump : Move::Go),
                      "jump-detour: a way 30 degrees beside the line wins, one of 45 loses");
            });
}

void CaseJumpPit()
{
    JumpCase(
        "jump-pit",
        []
        {
            JumpWorld jw = JumpGoal(30.0f);
            jw.world.slabs.push_back(Trench(10.0f, 9.0f, -3.0f, APART));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(70, run.jumps.empty() && run.arcs > 0, "jump-pit: no jump into a pit");
            Check(8, run.steps.back().report.state == State::NoProgress, "jump-pit: no progress is said");
        });
    // The damage: {the drop, the health, the share an entry states, whether it is taken}
    struct Fall
    {
        float drop;
        float health;
        float stated;
        bool taken;
    };
    for (Fall const fall :
         {Fall{25.0f, 1.0f, -1.0f, false}, Fall{15.0f, 0.05f, -1.0f, false}, Fall{15.0f, 1.0f, -1.0f, true},
          Fall{25.0f, 1.0f, 0.4f, true}, Fall{20.0f, 1.0f, 0.0f, false}, Fall{10.0f, 1.0f, 0.0f, true}})
        JumpCase(
            "jump-damage",
            [fall]
            {
                JumpWorld jw = JumpGoal(40.0f);
                jw.world.slabs.push_back(Trench(4.0f, FAR, -fall.drop, BOTH));
                jw.health = fall.health;
                jw.script.walk[0].fall = fall.stated;
                return jw;
            },
            [fall](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 40);
                Check(70, run.arcs > 0 && !run.jumps.empty() == fall.taken, "jump-damage: within the limit alone");
            });
    // A slow fall of more than the horizon
    JumpCase(
        "jump-late",
        []
        {
            JumpWorld jw = JumpGoal(60.0f);
            jw.world.slabs.push_back(Trench(4.0f, FAR, -25.0f, BOTH));
            jw.fallSpeedMax = 7.0f;
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 40);
            Check(70, run.jumps.empty() && run.arcs > 0, "jump-late: no jump that lands after the horizon");
        });
    // Which floor a landing must lead to: a keep-out alone asks for the main one
    for (std::uint8_t const floor : {GOAL_FLOOR, MAIN_FLOOR})
        JumpCase(
            "jump-floor",
            [floor]
            {
                JumpWorld jw;
                jw.world.bot.speed = 7.0f;
                Corridor(jw, 2.0f);
                jw.world.slabs.push_back(Trench(2.5f, FAR, -5.0f, floor));
                jw.script.walk.push_back(PointEntry({-4.0f, 0.0f}, Kind::FartherThan, 10.0f, Rank::FightDanger));
                return jw;
            },
            [floor](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 20);
                Check(70, run.arcs > 0 && !run.jumps.empty() == (floor == MAIN_FLOOR),
                      "jump-floor: a keep-out asks for the main floor");
            });
}

// No hopping: a target between two edges, fires on both sides, a ring of rocks
void CaseJumpHops()
{
    JumpCase(
        "jump-past",
        []
        {
            JumpWorld jw = JumpGoal(6.0f);
            jw.world.slabs.push_back(Trench(4.0f, 4.0f, -25.0f, BOTH));
            jw.script.walk[0].range = 1.0f;
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 60);
            Check(71, run.jumps.empty() && run.arcs > 0, "jump-past: no jump to a place as far from it");
        });
    for (bool const deep : {true, false})
        JumpCase(
            "jump-fires",
            [deep]
            {
                JumpWorld jw;
                jw.world.bot.speed = 7.0f;
                // Only straight ahead is cut: every other direction would be asked before it
                jw.world.unknownOn = true;
                jw.world.unknownFrom = 0.1f;
                jw.world.unknownWidth = TWO_PI - 0.2f;
                jw.world.slabs.push_back(Trench(1.5f, 4.0f, -30.0f, APART));
                // The jump lands at about 6.8
                jw.script.walk.push_back(PointEntry({-6.0f, 0.0f}, Kind::FartherThan, 10.0f, Rank::FightDanger));
                jw.script.walk.push_back(
                    PointEntry({6.8f, deep ? 6.2f : 9.0f}, Kind::FartherThan, 10.0f, Rank::FightDanger));
                return jw;
            },
            [deep](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 60);
                Check(71, run.arcs > 0 && run.jumps.size() == (deep ? 0u : 1u),
                      "jump-fires: a jump out of a fire into one as deep, or back");
            });
    // Found by the search: over a trench, back over it, and by a walk to where the first jump was, round for ever
    JumpCase(
        "jump-return",
        []
        {
            JumpWorld jw;
            World& world = jw.world;
            world.bot.speed = 7.0f;
            world.isStatic = true;
            world.slabs = {{{2.671f, 4.917f}, 1.767f, 21.254f, 0.12f, -5.0f, BOTH},
                           {{-1.569f, -10.505f}, 1.437f, 24.197f, 5.931f, -5.0f, BOTH},
                           {{-2.202f, 0.815f}, 1.746f, 18.88f, 3.181f, -5.0f, BOTH},
                           {{6.076f, -4.886f}, 1.696f, 6.449f, 4.259f, -5.0f, BOTH},
                           {{6.146f, 5.21f}, 2.0f, 2.0f, 2.569f, 0.0f, BOTH}};
            Body target = Enemy(1, {4.247f, -8.52f});
            target.unit.z = -5.0f;
            target.unit.allowedSpeed = 0.0f;
            world.bodies.push_back(target);
            jw.script.walk = {UnitEntry(1, Kind::Within, 3.944f, Rank::FightReach),
                              PointEntry({19.678f, -26.312f}, Kind::Within, 1.0f, Rank::FightPlace),
                              PointEntry({-4.848f, -11.3f}, Kind::FartherThan, 4.981f, Rank::FightDanger),
                              PointEntry({4.243f, 7.331f}, Kind::FartherThan, 6.281f, Rank::FightPlace),
                              PointEntry({4.619f, -3.268f}, Kind::FartherThan, 8.006f, Rank::FightPlace),
                              PointEntry({0.811f, 2.098f}, Kind::FartherThan, 4.025f, Rank::FightDanger)};
            world.bot.facing = 4.109f;
            return jw;
        },
        [](JumpWorld& jw)
        {
            playCommitMs = COMMIT_PLAY_MS;
            JumpRun const run = PlayJumps(jw, 80);
            playCommitMs = 0;
            Check(71, !run.jumps.empty() && run.jumps.size() <= 3, "jump-return: round and round over a trench");
        });
    // Three rocks a jump apart, their breaks at two ranks: it ends, and no place is come back to that is no better
    currentCase = "jump-ring";
    // Each a little worse than the one before at the upper rank and better at the lower one: not all three
    RankBreaks const one{3.2f, 6.0f};
    RankBreaks const two{2.9f, 11.6f};
    RankBreaks const three{3.0f, 7.2f};
    Check(71, !(JumpBetter(two, one) && JumpBetter(three, two) && JumpBetter(one, three)),
          "jump-ring: three places, each better than the one before");
    Generator rng(SEED);
    long jumps = 0;
    int const rings = mutant == Mutant::None ? 400 : 40;
    for (int i = 0; i < rings; ++i)
    {
        currentSeed = static_cast<std::uint32_t>(i);
        JumpWorld jw;
        World& world = jw.world;
        world.bot.speed = 7.0f;
        world.slabs.push_back(Box(-FAR, FAR, -FAR, FAR, -30.0f, APART));
        float const turn = rng.Range(0.0f, TWO_PI);
        std::array<Point, 3> rocks;
        for (std::size_t k = 0; k < rocks.size(); ++k)
        {
            float const angle = turn + static_cast<float>(k) * TWO_PI / 3.0f;
            float const away = rng.Range(3.3f, 3.9f);
            rocks[k] = {std::cos(angle) * away, std::sin(angle) * away};
            Slab rock = Box(-1.5f, 1.5f, -1.5f, 1.5f, 0.0f, BOTH);
            rock.at = rocks[k];
            rock.angle = rng.Range(0.0f, TWO_PI);
            world.slabs.push_back(rock);
        }
        world.bot.x = rocks[0].x;
        world.bot.y = rocks[0].y;
        jw.script.walk.push_back(PointEntry({0.0f, 0.0f}, Kind::Within, 1.0f, Rank::FightReach));
        jw.script.walk.push_back(
            PointEntry({rng.Range(-25.0f, 25.0f), rng.Range(-25.0f, 25.0f)}, Kind::Within, 1.0f, Rank::FightPlace));
        JumpRun const run = PlayJumps(jw, 60);
        // No walk has its stretch on a rock: jumps alone. A place left is come back to only as the better one
        std::array<Unit, UNITS_MAX> units{};
        std::vector<Wish> const wishes = StatedWishes(JumpInput(jw, run, units), run.steps[0].prepared);
        auto const breaksAt = [&](Point at) { return StandingAt(wishes, {at.x, at.y}); };
        bool hops = false;
        for (std::size_t k = 0; k < run.jumps.size(); ++k)
            for (std::size_t m = 0; m <= k; ++m)
            {
                Point const lands{run.jumps[k].decision.endX, run.jumps[k].decision.endY};
                hops = hops || (Length(Sub(lands, run.jumps[m].from)) < 0.5f &&
                                IsBetter(breaksAt(lands), breaksAt(run.jumps[m].from)) == Verdict::No);
            }
        jumps += static_cast<long>(run.jumps.size());
        Check(71, !hops && (run.jumps.empty() || run.jumps.back().step < 50),
              "jump-ring: back at a place that is no better, or it never ends");
    }
    currentSeed = 0;
    if (mutant != Mutant::None)
        return;
    std::printf("jump-ring: %ld jumps in %d rings of three rocks\n", jumps, rings);
    Check(0, jumps >= 40, "jump-ring: hardly a jump to judge");
}

// A sleeping creature of a lower floor, out of its height band from up here
void SleepsBelow(JumpWorld& jw, Point at, float z, float reach)
{
    Body body = Enemy(50, at, reach);
    body.unit.z = z;
    jw.world.bodies.push_back(body);
    jw.band = 5.0f;
}

void CaseJumpBelow()
{
    for (bool const near : {true, false})
        JumpCase(
            "jump-below",
            [near]
            {
                JumpWorld jw = JumpGoal(40.0f);
                jw.world.slabs.push_back(Trench(3.0f, FAR, -8.0f, BOTH));
                SleepsBelow(jw, near ? Point{11.0f, 0.0f} : Point{11.0f, 30.0f}, -8.0f, 8.0f);
                return jw;
            },
            [near](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, near ? 1 : 10);
                Check(69, run.arcs > 0 && run.jumps.size() == (near ? 0u : 1u),
                      "jump-below: beside a creature it could not see from above");
            });
    // Across the circle of one that is in its band only on the way down; then with it far aside
    for (bool const near : {true, false})
        JumpCase(
            "jump-fresh",
            [near]
            {
                JumpWorld jw = JumpGoal(40.0f);
                jw.world.slabs.push_back(Trench(1.0f, FAR, -14.0f, BOTH));
                SleepsBelow(jw, {5.0f, near ? 1.5f : 30.0f}, -6.0f, 0.5f);
                return jw;
            },
            [near](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 1);
                Check(69, run.arcs > 0 && run.jumps.size() == (near ? 0u : 1u),
                      "jump-fresh: the flight across a new creature's circle");
            });
    // Out of a flight's three the one that wakes nobody, not the first
    JumpCase(
        "jump-below-flight",
        []
        {
            JumpWorld jw;
            jw.world.bot.speed = 7.0f;
            jw.world.slabs.push_back(Trench(0.8f, FAR, -8.0f, BOTH));
            jw.script.walk.push_back(PointEntry({-20.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
            SleepsBelow(jw, {7.2f, 0.0f}, -8.0f, 1.0f);
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 1);
            Decision const& d = run.steps[0].decision;
            std::size_t const ahead = NearestDirection(jw.world.bot.facing);
            Check(
                0,
                d.move == Move::Jump && run.arcsMost == 3 && d.candidate != ahead && !run.steps[0].report.enteredCount,
                "jump-below-flight: the jump that wakes nobody");
        });
}

// A bot on a rock over a pit, a chaser's home behind it
JumpWorld JumpRock(Point home)
{
    JumpWorld jw;
    jw.world.bot.speed = 7.0f;
    jw.world.slabs.push_back(Box(-FAR, FAR, -FAR, FAR, -30.0f, APART));
    jw.world.slabs.push_back(Box(-1.2f, 1.2f, -1.2f, 1.2f, 0.0f, BOTH));
    jw.script.walk.push_back(PointEntry(home, Kind::AwayFrom, 0.0f, Rank::FlightHome));
    return jw;
}

void CaseJumpFlight()
{
    for (Jumps const jumps : {Jumps::Any, Jumps::NoWay})
        JumpCase(
            "jump-last",
            [jumps]
            {
                JumpWorld jw = JumpRock({-10.0f, 0.0f});
                jw.jumps = jumps;
                jw.world.slabs.push_back(Box(4.5f, 30.0f, -0.6f, 0.6f, 0.0f, BOTH));
                return jw;
            },
            [](JumpWorld& jw)
            {
                std::size_t const ahead = NearestDirection(jw.world.bot.facing);
                JumpRun const run = PlayJumps(jw, 1);
                Output const& out = run.steps[0];
                Check(13,
                      out.arcs == DIRECTIONS && out.decision.move == Move::Jump && out.decision.candidate == ahead &&
                          out.report.state != State::NoWay,
                      "jump-last: every direction asked, and the one jump taken");
            });
    JumpCase(
        "jump-last-pit", [] { return JumpRock({-10.0f, 0.0f}); },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 1);
            Check(13,
                  run.steps[0].arcs == DIRECTIONS && run.steps[0].decision.move == Move::None &&
                      run.steps[0].report.state == State::NoWay,
                  "jump-last-pit: no way, once every direction was asked");
        });
    // The home beyond the second rock: there against the filter once, back with it, then no way
    JumpCase(
        "jump-leap",
        []
        {
            JumpWorld jw = JumpRock({25.0f, 0.0f});
            jw.world.slabs.push_back(Box(4.8f, 7.2f, -1.2f, 1.2f, 0.0f, BOTH));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 30);
            Check(71, run.jumps.size() == 2 && run.steps.back().report.state == State::NoWay,
                  "jump-leap: one jump against the filter a flight");
        });
    // Found by the search: every direction that gains is cut, and the walks lead back to where a hop leads out again
    JumpCase(
        "jump-corner",
        []
        {
            JumpWorld jw;
            World& world = jw.world;
            world.bot.speed = 7.0f;
            world.bot.facing = 4.241f;
            world.isStatic = true;
            world.slabs = {{{0.0f, 0.0f}, FAR, FAR, 0.0f, -30.0f, APART},
                           {{0.0f, 0.0f}, 5.64f, 2.72f, 3.153f, 0.0f, BOTH},
                           {{-5.65f, -4.13f}, 4.14f, 3.54f, 3.637f, -5.2f, BOTH},
                           {{-3.08f, -1.19f}, 1.06f, 4.44f, 4.763f, 0.0f, BOTH},
                           {{-1.64f, 5.82f}, 4.03f, 2.29f, 4.376f, 0.9f, BOTH},
                           {{4.94f, 2.23f}, 2.89f, 2.22f, 0.82f, 0.0f, BOTH}};
            for (Point const home : {Point{6.07f, 2.39f}, Point{16.15f, -11.95f}, Point{-2.87f, 9.94f},
                                     Point{7.69f, 11.81f}, Point{-10.05f, 2.64f}})
                jw.script.walk.push_back(PointEntry(home, Kind::AwayFrom, 0.0f, Rank::FlightHome));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 80);
            Check(71, !run.jumps.empty() && run.jumps.size() <= 4, "jump-corner: a flight hops in its corner for ever");
        });
    JumpCase(
        "jump-filter",
        []
        {
            JumpWorld jw;
            jw.world.bot.speed = 7.0f;
            jw.world.slabs.push_back(Trench(0.8f, FAR, -5.0f, BOTH));
            jw.script.walk.push_back(PointEntry({-20.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 1);
            Decision const& d = run.steps[0].decision;
            Check(17, d.move == Move::Jump && GainsOn(run.steps[0].prepared, d.candidate),
                  "jump-filter: the jump that leads away, not the walk that does not");
        });
    // Nor one back towards the home: that side is cut, the other has no answer, and a walk is open
    JumpCase(
        "jump-filter",
        []
        {
            JumpWorld jw;
            jw.world.bot.speed = 7.0f;
            jw.world.bot.facing = TWO_PI / 2.0f;
            jw.world.unknownOn = true;
            jw.world.unknownFrom = -1.65f;
            jw.world.unknownWidth = 3.3f;
            jw.world.slabs.push_back(Box(-FAR, -1.5f, -1.0f, 1.0f, -5.0f, BOTH));
            jw.script.walk.push_back(PointEntry({-20.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 1);
            Check(17, run.steps[0].decision.move == Move::Go && run.steps[0].refused > 0 && !run.arcs,
                  "jump-filter: no jump towards the home beside an open walk");
        });
    // The open walks clip a melee creature by less than a yard; ahead a drop, one strip of whose foot leads on, and on
    // the way down a caster's circle, seen from here by nobody: clipped as little the walk stays, beside it is jumped.
    // A wall ends every open way within the second: else what is cut is put back and never picked
    for (bool const inside : {true, false})
        JumpCase(
            "jump-caster",
            [inside]
            {
                JumpWorld jw;
                jw.world.bot.speed = 7.0f;
                jw.script.walk.push_back(PointEntry({-20.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
                jw.world.slabs.push_back(Box(1.0f, FAR, -FAR, 1.7f, -8.0f, APART));
                jw.world.slabs.push_back(Box(4.0f, FAR, 0.0f, FAR, -8.0f, APART));
                jw.world.slabs.push_back(Box(1.0f, FAR, -1.0f, 1.0f, -8.0f, BOTH));
                jw.world.walls.push_back({{-FAR, 5.4f}, {FAR, 5.4f}});
                jw.world.bodies.push_back(Fresh(50, {-1.84f, 7.41f}, 6.0f, false));
                jw.world.bodies.push_back(Fresh(51, {4.5f, inside ? -2.8f : -3.5f}, 3.0f, true));
                jw.world.bodies.back().unit.z = -6.0f;
                jw.band = 5.0f;
                return jw;
            },
            [inside](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 1);
                Check(16, run.arcs > 0 && (run.steps[0].decision.move == Move::Jump) != inside,
                      "jump-caster: a jump clips a caster, or is not taken beside it");
            });
    // A creature the flight crosses in its third interval, after the first second: only to come nearer the trail, that
    // is no way; with it aside it is
    for (bool const near : {true, false})
        JumpCase(
            "jump-over",
            [near]
            {
                JumpWorld jw;
                jw.world.bot.speed = 7.0f;
                jw.script.walk.push_back(PointEntry({-20.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
                jw.script.walk.push_back(PointEntry({60.0f, 0.0f}, Kind::Within, 3.0f, Rank::FlightTrail));
                jw.world.slabs.push_back(Box(1.0f, FAR, -FAR, 1.7f, -19.0f, APART));
                jw.world.slabs.push_back(Box(4.0f, FAR, 0.0f, FAR, -19.0f, APART));
                jw.world.slabs.push_back(Box(1.0f, FAR, -1.0f, 1.0f, -19.0f, BOTH));
                jw.world.bodies.push_back(Fresh(50, {8.5f, near ? 0.5f : 20.0f}, 1.0f, false));
                jw.world.bodies[0].unit.z = -15.0f;
                jw.band = 5.0f;
                return jw;
            },
            [near](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 1);
                Check(14, run.arcs > 0 && (run.steps[0].decision.move == Move::Jump) != near,
                      "jump-over: a jump enters a radius after its first second, or is not taken beside it");
            });
    // Two ways off a rock, both away from the home; what draws the bot nowhere here would do so at one of the landings
    JumpCase(
        "jump-trail",
        []
        {
            JumpWorld jw = JumpRock({-1.0f, 0.0f});
            for (float const side : {1.0f, -1.0f})
            {
                Slab strip = Box(-12.5f, 12.5f, -0.8f, 0.8f, 0.0f, BOTH);
                strip.angle = side * TWO_PI / 8.0f;
                strip.at = {17.0f * std::cos(strip.angle), 17.0f * std::sin(strip.angle)};
                jw.world.slabs.push_back(strip);
            }
            jw.world.bot.facing = TWO_PI / 8.0f;
            jw.script.walk.push_back(PointEntry({-0.5f, 12.0f}, Kind::Within, 3.0f, Rank::FlightTrail));
            return jw;
        },
        [](JumpWorld& jw)
        {
            std::size_t const faced = NearestDirection(jw.world.bot.facing + TWO_PI);
            JumpRun const run = PlayJumps(jw, 1);
            Check(18, run.steps[0].decision.move == Move::Jump && run.steps[0].decision.candidate == faced,
                  "jump-trail: a within that draws nowhere here chose the jump");
        });
    // What the flight goes into in its second interval is named
    JumpCase(
        "jump-pull",
        []
        {
            JumpWorld jw = JumpRock({-10.0f, 0.0f});
            jw.world.slabs.push_back(Box(4.5f, 30.0f, -0.6f, 0.6f, 0.0f, BOTH));
            jw.world.bodies.push_back(Fresh(50, {9.0f, 0.0f}, 4.0f, false));
            return jw;
        },
        [](JumpWorld& jw)
        {
            JumpRun const run = PlayJumps(jw, 1);
            Report const& report = run.steps[0].report;
            Check(9, run.steps[0].decision.move == Move::Jump && report.enteredCount == 1 && report.entered[0].id == 50,
                  "jump-pull: a creature entered later in the flight is named");
        });
}

// Where no arc is asked: under a kept heading, on a way, where jumps are not offered
void CaseJumpUnasked()
{
    for (bool const keeps : {true, false})
        JumpCase(
            "jump-heading",
            []
            {
                JumpWorld jw = JumpGoal(30.0f);
                jw.world.bodies[0].unit.y = -2.6f;
                jw.world.slabs.push_back(Box(2.2f, 6.2f, -FAR, 1.2f, -30.0f, APART));
                return jw;
            },
            [keeps](JumpWorld& jw)
            {
                // 30 degrees beside the way to the target, on the side that is open
                Unit const& goal = jw.world.bodies[0].unit;
                std::size_t heading = (NearestDirection(std::atan2(goal.y, goal.x) + TWO_PI) + 2) % DIRECTIONS;
                if (!Walkable(jw.world, {}, heading, jw.world.bot.speed * COMMIT_LOOK_SECONDS))
                    heading = (heading + DIRECTIONS - 4) % DIRECTIONS;
                playCommitMs = keeps ? COMMIT_PLAY_MS : 0;
                JumpRun run;
                Replace(run.list, SOURCE_WALK, jw.script.walk.data(), jw.script.walk.size(), run.now, RENEW_LAPSE_MS);
                run.memory.started = true;
                run.memory.headedAtMs = run.now - 100;
                run.memory.lastDirection = static_cast<std::uint8_t>(heading);
                Output const out = JumpDecide(jw, run);
                playCommitMs = 0;
                Check(65, keeps ? out.committed && !out.arcs : out.arcs > 0,
                      "jump-heading: no arc while a heading is kept");
            });
    for (int kind = 0; kind < 3; ++kind)
        JumpCase(
            kind == 0 ? "jump-way" : "jump-place",
            [kind]
            {
                JumpWorld jw = JumpGoal(30.0f);
                jw.world.slabs.push_back(Trench(10.0f, 4.0f, -30.0f, APART));
                if (kind == 0)
                {
                    jw.script.walk.push_back(PointEntry({30.0f, 0.0f}, Kind::Within, WAY_AIM_YARDS, Rank::Walk));
                    jw.script.walk.back().way = true;
                }
                else
                    jw.jumps = kind == 1 ? Jumps::NoWay : Jumps::Never;
                return jw;
            },
            [](JumpWorld& jw)
            {
                JumpRun const run = PlayJumps(jw, 40);
                Check(68, run.jumps.empty() && !run.arcs, "no arc on a way, or where no jump is offered");
            });
}

// A wobble or a quick turn is counted between two jumps, never across one
void CaseJumpHistory()
{
    currentCase = "jump-history";
    Decision jump;
    jump.move = Move::Jump;
    jump.candidate = 3;
    std::uint8_t const value = MoveOf(jump);
    Check(4, !Wobbles(2, value, 2, {}, {}) && !Wobbles(value, 5, value, {}, {}),
          "jump-history: a jump is no move of a wobble");
    for (bool const jumps : {false, true})
    {
        QuickTurns quick;
        quick.Add(2, 1000);
        quick.Add(9, 1200);
        if (jumps)
            quick.Add(value, 1400);
        quick.Add(2, 1600);
        Check(4, quick.count == (jumps ? 0u : 1u), "jump-history: a quick turn counted across a jump");
    }
}

void JumpCases()
{
    currentSeed = 0;
    CaseJumpGap();
    CaseJumpCrate();
    CaseJumpPit();
    CaseJumpHops();
    CaseJumpBelow();
    CaseJumpFlight();
    CaseJumpUnasked();
    CaseJumpHistory();
}

// ---- Jumps over generated worlds: today's worlds and the fleeing ones with slabs added

constexpr int JUMP_WORLDS = 800;
constexpr int JUMP_FLEE_WORLDS = 1200;
constexpr int JUMP_HOP_WORLDS = 1200;
constexpr int JUMP_MUTANT_WORLDS = 60;
constexpr int JUMP_STEPS = 80;
constexpr std::uint32_t JUMP_SEED = 20261228;

// Trenches, blocks and plateaus round the bot; one world in five is rocks over a pit, the bot on one of them
void AddSlabs(JumpWorld& jw)
{
    World& world = jw.world;
    Generator& g = world.rng;
    constexpr std::array<float, 12> TOPS{-30.0f, -20.0f, -14.0f, -8.0f, -5.0f, -5.0f,
                                         -2.5f,  -1.5f,  1.0f,   1.3f,  1.5f,  3.0f};
    constexpr std::array<std::uint8_t, 8> FLOORS{BOTH, BOTH, BOTH, BOTH, MAIN_FLOOR, GOAL_FLOOR, APART, APART};
    bool const rocks = g.Chance(0.2f);
    if (rocks)
    {
        bool const pit = g.Chance(0.6f);
        world.slabs.push_back(Box(-FAR, FAR, -FAR, FAR, pit ? -30.0f : -8.0f, pit ? APART : BOTH));
        Slab stand = Box(-1.0f, 1.0f, -1.0f, 1.0f, 0.0f, BOTH);
        stand.halfX = g.Range(0.8f, 6.0f);
        stand.halfY = g.Range(0.8f, 6.0f);
        stand.angle = g.Range(0.0f, TWO_PI);
        world.slabs.push_back(stand);
    }
    Point centre{};
    for (int i = g.Int(3, 10); i > 0; --i)
    {
        Slab slab;
        slab.angle = g.Range(0.0f, TWO_PI);
        float const kind = g.Range(0.0f, 1.0f);
        float const away = g.Range(0.0f, TWO_PI);
        if (rocks)
        {
            // Each a jump from the one before, or from the bot's
            centre = g.Chance(0.3f) ? Point{} : centre;
            centre = Add(centre, Scale(Point{std::cos(away), std::sin(away)}, g.Range(3.5f, 9.0f)));
            slab.at = centre;
            slab.halfX = g.Range(0.8f, 5.0f);
            slab.halfY = g.Range(0.8f, 5.0f);
            slab.top = g.Chance(0.6f) ? 0.0f : g.Range(-6.0f, 1.5f);
            slab.floor = g.Chance(0.8f) ? BOTH : FLOORS[static_cast<std::size_t>(g.Int(0, 7))];
            world.slabs.push_back(slab);
            continue;
        }
        slab.at = Scale(Point{std::cos(away), std::sin(away)}, g.Range(1.5f, 25.0f));
        if (kind < 0.4f)
        {
            slab.halfX = g.Range(10.0f, 40.0f);
            slab.halfY = g.Range(0.8f, 4.5f);
        }
        else
        {
            slab.halfX = kind < 0.7f ? g.Range(0.6f, 5.0f) : g.Range(5.0f, 20.0f);
            slab.halfY = kind < 0.7f ? g.Range(0.6f, 5.0f) : g.Range(5.0f, 20.0f);
        }
        slab.top = TOPS[static_cast<std::size_t>(g.Int(0, 11))];
        slab.floor = FLOORS[static_cast<std::size_t>(g.Int(0, 7))];
        world.slabs.push_back(slab);
    }
}

enum class JumpKind : std::uint8_t
{
    Fight,
    Flight,
    Hops
};

constexpr std::array<char const*, 3> JUMP_KINDS{"jump-search", "jump-flee-search", "jump-hop-search"};

// Worlds that tempt a bot to jump to and fro (71): all stands still, trenches it may jump and rocks about it, a target
// and a lower wish on other sides, harmful ground between
void MakeHopWorld(JumpWorld& jw)
{
    World& world = jw.world;
    Generator& g = world.rng;
    world.isStatic = true;
    world.bot.speed = 7.0f;
    world.bot.facing = g.Range(0.0f, TWO_PI);
    auto const around = [&](float low, float high)
    {
        float const angle = g.Range(0.0f, TWO_PI);
        return Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(low, high));
    };
    bool const joined = g.Chance(0.3f);
    for (int i = g.Int(2, 4); i > 0; --i)
    {
        Slab trench = Trench(0.0f, g.Range(2.0f, 4.5f), joined ? -5.0f : -30.0f, joined ? BOTH : APART);
        trench.at = around(1.5f, 12.0f);
        trench.angle = g.Range(0.0f, TWO_PI);
        trench.halfY = g.Range(4.0f, 30.0f);
        world.slabs.push_back(trench);
    }
    for (int i = g.Int(0, 3); i > 0; --i)
    {
        Slab rock = Box(-2.0f, 2.0f, -2.0f, 2.0f, 0.0f, BOTH);
        rock.at = around(1.5f, 12.0f);
        rock.angle = g.Range(0.0f, TWO_PI);
        world.slabs.push_back(rock);
    }
    Body target = Enemy(1, around(3.0f, 15.0f));
    target.unit.allowedSpeed = 0.0f;
    world.bodies.push_back(target);
    jw.script.walk.push_back(UnitEntry(1, Kind::Within, g.Range(0.5f, 5.0f), Rank::FightReach));
    jw.script.walk.push_back(PointEntry(around(5.0f, 40.0f), Kind::Within, 1.0f, Rank::FightPlace));
    for (int i = g.Int(0, 4); i > 0; --i)
        jw.script.walk.push_back(PointEntry(around(2.0f, 14.0f), Kind::FartherThan, g.Range(3.0f, 9.0f),
                                            g.Chance(0.7f) ? Rank::FightDanger : Rank::FightPlace));
    jw.onFloor = true;
    playCommitMs = g.Chance(0.5f) ? COMMIT_PLAY_MS : 0;
}

void MakeJumpWorld(JumpWorld& jw, JumpKind kind)
{
    if (kind == JumpKind::Hops)
    {
        MakeHopWorld(jw);
        return;
    }
    bool const flee = kind == JumpKind::Flight;
    World& world = jw.world;
    Generator& g = world.rng;
    if (flee)
        MakeFleeWorld(world, jw.script);
    else
        MakeWorld(world, jw.script);
    if (flee && g.Chance(0.25f))
    {
        world.isStatic = true;
        for (Body& body : world.bodies)
        {
            body.mover = Mover::Stand;
            body.unit.moving = false;
            body.unit.allowedSpeed = 0.0f;
        }
    }
    AddSlabs(jw);
    jw.onFloor = true;
    playCommitMs = g.Chance(0.5f) ? COMMIT_PLAY_MS : 0;
    jw.band = g.Chance(0.75f) ? 5.0f : NO_BAND_YARDS;
    jw.health = g.Range(0.1f, 1.0f);
    jw.fallSpeedMax = g.Chance(0.1f) ? 7.0f : 1e9f;
    float const offered = g.Range(0.0f, 1.0f);
    jw.jumps = offered < 0.85f ? Jumps::Any : offered < 0.97f ? Jumps::NoWay : Jumps::Never;
    constexpr std::array<float, 4> FALLS{0.0f, 0.05f, 0.4f, 1.0f};
    for (Entry& entry : jw.script.walk)
        if (g.Chance(0.15f))
            entry.fall = FALLS[static_cast<std::size_t>(g.Int(0, 3))];
    // Harmful ground, above a flight's keep-outs as above every other rank here
    if (g.Chance(0.25f))
    {
        float const angle = g.Range(0.0f, TWO_PI);
        float const yards = g.Range(0.0f, 12.0f);
        jw.script.walk.push_back(PointEntry({std::cos(angle) * yards, std::sin(angle) * yards}, Kind::FartherThan,
                                            g.Range(3.0f, 10.0f), Rank::FightDanger));
    }
}

void SearchJumps(int worlds, JumpKind kind, bool record, std::uint32_t first = JUMP_SEED)
{
    jumpCount = {};
    for (int i = 0; i < worlds; ++i)
    {
        std::uint32_t const seed = first + static_cast<std::uint32_t>(i) * 7919u;
        currentSeed = seed;
        currentCase = JUMP_KINDS[static_cast<std::size_t>(kind)];
        JumpWorld jw;
        jw.world = World(seed);
        MakeJumpWorld(jw, kind);
        long const failedBefore = tally.failed;
        PlayJumps(jw, JUMP_STEPS);
        if (record && tally.failed > failedBefore && counterexamples++ < 10)
            std::printf("counterexample: %s %u (%ld failing checks)\n", currentCase, seed, tally.failed - failedBefore);
    }
    playCommitMs = 0;
    currentSeed = 0;
    if (!record)
        return;
    JumpCount const& c = jumpCount;
    std::printf(
        "%s: %d worlds from seed %u, %ld steps, %ld with a cut, %ld asked, %ld jumps (%ld over a walk), %ld "
        "without a way; %ld steps too near a limit to judge; jumps judged for 14 %ld, beside a clip for 16 %ld, "
        "with fresh creatures that move %ld; returns %ld\n",
        JUMP_KINDS[static_cast<std::size_t>(kind)], worlds, first, c.steps, c.offered, c.asked, c.jumps, c.overWalk,
        c.noWay, c.unsure, c.clear, c.clip, c.moving, c.returns);
    Check(0, c.jumps >= worlds / 4 && c.unsure * 20 < c.asked, "hardly a jump to judge, or too many not judged");
}

// One world of the searches by its seed, step by step
void TraceJump(JumpKind kind, std::uint32_t seed)
{
    currentSeed = seed;
    traceSeed = seed;
    JumpWorld jw;
    jw.world = World(seed);
    MakeJumpWorld(jw, kind);
    for (Body const& body : jw.world.bodies)
        std::printf("unit %llu (%.2f, %.2f) z %.1f mover %d reach %.1f casts %d state %d speed %.1f angle %.2f\n",
                    static_cast<unsigned long long>(body.unit.id), body.unit.x, body.unit.y,
                    HeightAt(jw.world, {body.unit.x, body.unit.y}), static_cast<int>(body.mover), body.unit.aggroReach,
                    body.unit.attacksFromRange ? 1 : 0, static_cast<int>(body.unit.state), body.unit.allowedSpeed,
                    body.unit.moveAngle);
    for (Entry const& e : jw.script.walk)
        std::printf("entry unit %llu anchor %d kind %d range %.1f rank %u at (%.2f, %.2f) fall %.2f\n",
                    static_cast<unsigned long long>(e.unitId), static_cast<int>(e.anchor), static_cast<int>(e.kind),
                    e.range, e.rank, e.x, e.y, e.fall);
    for (Slab const& slab : jw.world.slabs)
        std::printf("slab (%.2f, %.2f) half %.2f %.2f angle %.3f top %.1f floor %d\n", slab.at.x, slab.at.y, slab.halfX,
                    slab.halfY, slab.angle, slab.top, slab.floor);
    std::printf("band %.1f pet %.1f health %.2f static %d commit %u facing %.3f\n", jw.band, jw.world.bot.petYards,
                jw.health, jw.world.isStatic ? 1 : 0, playCommitMs, jw.world.bot.facing);
    PlayJumps(jw, JUMP_STEPS);
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 115> MUTANTS{{
    {Mutant::ShoreIgnored, "lets a chaser follow past its shore", 75},
    {Mutant::ShoreStopsSwimmer, "stops one that can follow at the shore", 75},
    {Mutant::ShoreReachKept, "keeps the whole reach of one that cannot come", 75},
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
    {Mutant::WatchEndsAtStop, "ends the watch at a stop of the walk", 20},
    {Mutant::WatchLooksAtStop, "looks while the bot stands on its walk", 20},
    {Mutant::WatchEndsInFight, "ends the watch of a standing order in a fight", 20},
    {Mutant::WatchLooksInFight, "looks in a fight", 20},
    {Mutant::StandUnwatched, "watches no bot that only stands", 20},
    {Mutant::StandLooksOnOrder, "takes a bot with its walk's order as one that only stands", 20},
    {Mutant::PostedLeads, "leads off a bot that stands in a dungeon", 20},
    {Mutant::PostedNewOnly, "wakes no posted bot for a known creature that comes near", 21},
    {Mutant::StandHoldsOrder, "keeps a bot that stood from its walk", 20},
    {Mutant::AttentionNearOnly, "gives attention within 30 yd only", 21},
    {Mutant::AttentionStill, "takes the creatures as standing", 21},
    {Mutant::AttentionAnySide, "gives every unit attention", 22},
    {Mutant::WalkOffWay, "counts every creature as on the way", 23},
    {Mutant::WalkRoundsTarget, "keeps the order's own target out", 24},
    {Mutant::WalkUnknownTakes, "takes an unknown judgement as a take", 25},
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
    {Mutant::WalkOpensUnseen, "opens the fight on a creature out of sight", 48},
    {Mutant::WalkChosenUnbound, "keeps a creature chosen past its bound", 49},
    {Mutant::UnheardHeld, "holds a walk that nobody hears", 0},
    {Mutant::HeardForgotten, "lets a walk go before its owner read it", 0},
    {Mutant::UnreadHeld, "holds a walk whose owner never reads its give-up", 0},
    {Mutant::TurnTakesNew, "counts the turn a give-up came up in as its reader's", 0},
    {Mutant::RepeatsAtOnce, "lets the same walk go again at once", 0},
    {Mutant::RepeatIsAnyEnd, "takes another end for the same walk", 0},
    {Mutant::RepeatIsAnyCreature, "takes another creature's give-up for the same walk", 0},
    {Mutant::WalkDoorForHeld, "attacks the order's held target through the door", 50},
    {Mutant::WalkOrderEndOnly, "takes the point of a walk's order for the walk's end", 55},
    {Mutant::WalkGoalOpens, "opens the fight on the walk's named goal", 57},
    {Mutant::WalkGoalNoLapse, "keeps the walk's named goal past its bound", 57},
    {Mutant::FightRefuses, "refuses raw orders while only the fight holds entries", 20},
    {Mutant::WayKeepOutsWhole, "judges a keep-out over the whole look-ahead with a way under the move", 62},
    {Mutant::WayMarginDefault, "keeps its own margin where the way passes nearer", 63},
    {Mutant::WayMarginAny, "takes any margin a way leaves", 63},
    {Mutant::WayMarginExact, "leaves no room for a step beside the way", 63},
    {Mutant::WayForgetsHidden, "walks into one it saw on this walk and does not see now", 62},
    {Mutant::WayMoveWhole, "steps past the way's point", 64},
    {Mutant::WayAimPassed, "asks for no more than the distance a point is passed at", 64},
    {Mutant::CommitNoEnd, "keeps a heading for ever", 65},
    {Mutant::CommitIntoWall, "keeps a heading towards a wall", 65},
    {Mutant::CommitIntoDanger, "keeps a heading into harmful ground", 65},
    {Mutant::CommitIntoFresh, "keeps a heading into a fresh creature's circle", 65},
    {Mutant::CommitOverStanding, "keeps a heading over standing", 65},
    {Mutant::CommitInFlight, "keeps a fleeing bot's heading", 65},
    {Mutant::CommitSkillSwapped, "lets the best bot keep a heading longest", 65},
    {Mutant::FleeIntoWall, "takes a heading into a wall for a fleeing bot's way out", 16},
    {Mutant::OrderRefused, "keeps an order from a bot behind cover", 20},
    {Mutant::OrderIsNoWalk, "takes only a plain move for a walk", 20},
    {Mutant::HideUnderReach, "lets the reach pull a bot out of its hide", 59},
    {Mutant::NoCloseWay, "rests short of a close point", 58},
    {Mutant::CloseWayFirst, "walks to a close point whatever a higher rank wants", 58},
    {Mutant::GroundAskedOnce, "takes a walk begun on a polygon's edge for a blocked one", 61},
    {Mutant::GroundNotWalkedBack, "walks on from beyond a real edge", 61},
    {Mutant::EveryEntryLate, "takes the chased unit late for a keep-out too", 66},
    {Mutant::JumpUnasked, "jumps without asking for the arc", 1},
    {Mutant::JumpForgetsWalk, "charges a walk by its places alone against a jump", 2},
    {Mutant::JumpForLooks, "asks for a jump at every edge", 3},
    {Mutant::JumpIsWalk, "counts a jump as the walk of its direction", 4},
    {Mutant::JumpPullsUnsaid, "names only the creatures of a jump's first interval", 9},
    {Mutant::JumpAsksAll, "asks for a jump in every cut direction", 10},
    {Mutant::NoWayUnasked, "says no way before asking for a jump", 13},
    {Mutant::JumpFirstSecond, "judges a flight's jump over its first second", 14},
    {Mutant::JumpFirstAsked, "takes the first jump of a flight that counts", 14},
    {Mutant::JumpClipsCaster, "takes the mean of a caster's circle on a jump", 16},
    {Mutant::JumpAgainstFilter, "asks for jumps that do not gain", 17},
    {Mutant::JumpSeesTrail, "works out at the landing what draws a flight", 18},
    {Mutant::JumpStopped, "decides in the air as on the ground", 39},
    {Mutant::JumpBreaksHeading, "asks for a jump under a kept heading", 65},
    {Mutant::JumpKeepsHeading, "keeps a jump as a heading", 65},
    {Mutant::JumpOpensWay, "takes a direction with an arc for an open one", 67},
    {Mutant::JumpAnywhere, "jumps where none is offered", 68},
    {Mutant::JumpNoPrice, "jumps at no price", 69},
    {Mutant::JumpPassingBy, "counts a within on a jump's way", 69},
    {Mutant::JumpFreeWay, "counts nothing a jump goes into on its way", 69},
    {Mutant::JumpBlindBelow, "judges a landing by the keep-outs seen from above", 69},
    {Mutant::JumpIntoPit, "jumps to any floor", 70},
    {Mutant::JumpAnyDamage, "jumps at any damage", 70},
    {Mutant::JumpLate, "jumps beyond the horizon", 70},
    {Mutant::JumpIntoTrench, "takes the first to land, however low", 70},
    {Mutant::JumpStandCharged, "charges standing for its way too", 71},
    {Mutant::JumpTolerant, "lets a jump be a little worse than standing", 71},
    {Mutant::JumpLeapsAgain, "leaps against the filter again and again", 71},
    {Mutant::JumpGoesBack, "jumps back to where it came from though nothing has changed", 71},
    {Mutant::JumpFleesOnSpot, "hops in a corner a flight's jumps have led it to already", 71},
}};

void Mutants(bool jumpsAlone = false)
{
    for (MutantRow const& row : MUTANTS)
    {
        bool const jumps = row.mutant >= Mutant::JumpUnasked && row.mutant < Mutant::ShoreIgnored;
        if (jumpsAlone && !jumps)
            continue;
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        mutant = row.mutant;
        if (jumps)
        {
            JumpCases();
            for (JumpKind const kind : {JumpKind::Fight, JumpKind::Flight, JumpKind::Hops})
                SearchJumps(JUMP_MUTANT_WORLDS, kind, false);
        }
        else
        {
            HandMade();
            CaseWay();
            CaseCommitment();
            if (row.invariant == 65)
                SearchCommit(COMMIT_MUTANT_WORLDS);
            Search(MUTANT_WORLDS, false);
            SearchFlee(FLEE_MUTANT_WORLDS, false);
            SearchWatch(WATCH_MUTANT_WORLDS, false);
            SearchWalk(WALK_MUTANT_WORLDS, false);
            ThreatCases();
            SearchThreat(THREAT_MUTANT_WORLDS, false);
        }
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
    constexpr std::array<char const*, 6> passes{
        "open floor",     "every direction refused",           "fleeing, open floor",
        "a way under it", "three directions asked for a jump", "a flight that asks all 24 for a jump"};
    for (int pass = 0; pass < 6; ++pass)
    {
        World world(SEED);
        world.bot.speed = 7.0f;
        Script script;
        SetPlace(world, script, {40.0f, 5.0f});
        script.walk[0].way = pass == 3;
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
        if (pass == 2 || pass == 5)
        {
            script.walk.resize(LIST_MAX - 5);
            for (int home = 0; home < 5; ++home)
                script.walk.push_back(
                    PointEntry({-10.0f + static_cast<float>(home), -8.0f + 4.0f * static_cast<float>(home)},
                               Kind::AwayFrom, 0.0f, Rank::FlightHome));
        }
        if (pass == 1 || pass >= 4)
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
        in.jumps = pass >= 4 ? Jumps::Any : Jumps::Never;
        auto ground = [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); };
        // Every arc a wall stops but the last, and no landing better than the place it leaves: the most work
        auto arc = [&](ArcAsk const& ask)
        {
            ArcAnswer answer;
            answer.wall = ask.takeOff == TakeOff::Jump;
            answer.lands = true;
            answer.floor = LandingFloor::Joined;
            answer.seconds = 1.5f;
            answer.x = 0.1f * std::cos(ask.angle);
            answer.y = 0.1f * std::sin(ask.angle);
            return answer;
        };
        constexpr int calls = 2000;
        Memory memory;
        Output last;
        float sink = 0.0f;
        auto const start = std::chrono::steady_clock::now();
        for (int i = 0; i < calls; ++i)
        {
            in.memory = memory;
            in.nowMs = 1000 + static_cast<std::uint32_t>(i);
            last = Decide(in, ground, arc);
            memory = last.memory;
            memory.fled = {};  // else no landing counts after the first
            sink += last.decision.endX;
        }
        double const us =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
        std::printf(
            "time per decision at the largest counts (%zu units, %zu entries, %s): %.1f us, %u ground tests, "
            "%u rank breaks, %u arcs a step%s\n",
            last.prepared.unitCount, last.prepared.entryCount, passes[static_cast<std::size_t>(pass)], us,
            last.groundTests, last.measured, last.flown, sink == 12345.0f ? "." : "");
        if (pass >= 4)
            Check(10, last.arcs == (pass == 4 ? JUMP_DIRECTIONS_MAX : DIRECTIONS), "the timing asks as it says");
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

// `seeds <first> <count> [<commit ms>]`: the searches from other seeds; what fails, by invariant and world
int Seeds(std::uint32_t first, int count, std::uint32_t commitMs)
{
    playCommitMs = commitMs;
    int failed = 0;
    for (int i = 0; i < count; ++i)
    {
        playSeed = first + static_cast<std::uint32_t>(i);
        for (bool const way : {false, true})
        {
            tally = Tally{};
            if (way)
                SearchWay(WAY_WORLDS);
            else
                Search(SEARCH_WORLDS, false);
            if (!tally.failed)
                continue;
            ++failed;
            std::printf("seed %u%s:", playSeed, way ? " with a way" : "");
            for (int k = 0; k <= INVARIANTS; ++k)
                if (tally.failedBy[k])
                    std::printf(" invariant %d %ld", k, tally.failedBy[k]);
            std::printf("\n");
        }
    }
    std::printf(
        "seeds: %d from %u, commit %u ms, %d searches failed; alternations %ld beside the heading, %ld after "
        "its commitment ended\n",
        count, first, commitMs, failed, committedWobbles[0], committedWobbles[1]);
    return failed ? 1 : 0;
}

// `corridors <first> <count>`: a fleeing bot's corridors from other seeds, each that fails with its numbers.
// `corridor <seed> <number>`: the steps of one, between two melee creatures, then beside a caster
int Corridors(char** argv)
{
    std::uint32_t const first = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
    int const count = std::atoi(argv[3]);
    corridorsOnly = true;
    tally.quiet = true;
    if (std::strcmp(argv[1], "corridor") == 0)
    {
        for (bool const caster : {false, true})
        {
            traceCase = caster ? "flee-caster" : "flee-between";
            CaseFleeCorridors(caster, first, count);
        }
        return 0;
    }
    for (int i = 0; i < count; ++i)
        for (bool const caster : {false, true})
            CaseFleeCorridors(caster, (first + static_cast<std::uint32_t>(i)) * 1000003u);
    std::printf(
        "corridors: %d seeds from %u, %d of a kind; failing checks: between two melee %ld, beside a caster %ld,"
        " all %ld\n",
        count, first, count * 12, tally.failedBy[15], tally.failedBy[16], tally.failed);
    return tally.failed ? 1 : 0;
}

// Water (water-movement WM10b, designs/steering-3d.md): open water over a bed with solid blocks in it, the ceiling at 0
constexpr float SWIM_SPEED = 4.72f;
constexpr float BED = -40.0f;
constexpr float AIR_YARDS = 0.1f;

struct Block
{
    Point3 low;
    Point3 high;
};

// What a step asked of the water, in its order
struct WaterLog
{
    struct Asked
    {
        Point3 from;
        Point3 to;
        GroundAnswer answer;
    };

    std::array<Asked, 3 * DIRECTIONS_IN_SPACE> asked{};
    std::uint32_t count = 0;
};

struct Pool;
void CheckWater(Pool const& pool, OutputAt<Point3> const& out, WaterLog const& log, std::size_t allocated);

struct Pool
{
    Pool(Point3 const& at)
    {
        in.bot.x = at.x;
        in.bot.y = at.y;
        in.bot.z = at.z;
        in.bot.speed = SWIM_SPEED;
        in.ceiling = 0.0f;
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.dangerRank = RankOf(Rank::FightDanger);
        in.nowMs = 1000;
    }

    Input in;
    std::vector<Block> blocks;
    std::vector<Unit> units;
    std::vector<Entry> entries;
    std::vector<Block> uncovered;  // by no box file: whether it is water is not known
    float bed = BED;
    Ground everywhere = Ground::Floor;
    std::vector<Unit> decidedOn;  // the units and the bot as the last step saw them
    Bot decidedAt;

    Point3 At() const { return {in.bot.x, in.bot.y, in.bot.z}; }

    // Exact: the first place of the line on the bed or in a block
    GroundAnswer Water(Point3 const& from, Point3 const& to) const
    {
        float share = 1.0f;
        if (to.z < bed)
            share = std::max(0.0f, (bed - from.z) / (to.z - from.z));
        Point3 const way = Sub(to, from);
        // The share of the line at which it goes into a block; above 1 where it does not
        auto const enters = [&](Block const& block)
        {
            float enter = 0.0f;
            float leave = 1.0f;
            auto cut = [&](float at, float along, float low, float high)
            {
                if (along == 0.0f)
                {
                    if (at <= low || at >= high)
                        leave = -1.0f;
                    return;
                }
                float const a = (low - at) / along;
                float const b = (high - at) / along;
                enter = std::max(enter, std::min(a, b));
                leave = std::min(leave, std::max(a, b));
            };
            cut(from.x, way.x, block.low.x, block.high.x);
            cut(from.y, way.y, block.low.y, block.high.y);
            cut(from.z, way.z, block.low.z, block.high.z);
            return enter < leave ? enter : 2.0f;
        };
        for (Block const& block : blocks)
            share = std::min(share, enters(block));
        Ground status = everywhere;
        for (Block const& block : uncovered)
            if (enters(block) <= share)
                status = Ground::Unknown;
        Point3 const end = Add(from, Scale(way, share));
        return {status, share * Length(way), end.x, end.y, end.z};
    }

    OutputAt<Point3> Step()
    {
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = entries.size();
        WaterLog log;
        auto const water = [&](Point3 const& from, Point3 const& to)
        {
            Check(0, from.z <= in.ceiling && to.z <= in.ceiling + EPS, "water: a line above the ceiling was asked for");
            GroundAnswer const answer = Water(from, to);
            if (log.count < log.asked.size())
                log.asked[log.count] = {from, to, answer};
            ++log.count;
            return answer;
        };
        std::size_t const before = allocations;
        OutputAt<Point3> const out = Decide(in, water);
        CheckWater(*this, out, log, allocations - before);
        return out;
    }

    // Decides, then swims STEP_SECONDS of the order; the units go on
    OutputAt<Point3> Swim()
    {
        OutputAt<Point3> const out = Step();
        in.memory = out.memory;
        in.nowMs += STEP_MS;
        if (out.decision.move == Move::Go)
        {
            Point3 const from{in.bot.x, in.bot.y, std::min(in.bot.z, in.ceiling)};
            Point3 const way = Sub({out.decision.endX, out.decision.endY, out.decision.endZ}, from);
            float const yards = Length(way);
            float swims = std::min(yards, in.bot.speed * STEP_SECONDS);
            // A way that ends at a block ends a hair before it
            if (swims == yards && yards > AIR_YARDS &&
                Water(from, Add(from, Scale(way, 1.0f + 0.01f / yards))).reached < yards + 0.009f)
                swims -= 0.005f;
            Point3 const at = Add(from, Scale(way, swims / std::max(yards, EPS)));
            in.bot.x = at.x;
            in.bot.y = at.y;
            in.bot.z = at.z;
        }
        UnitsGo();
        return out;
    }

    void UnitsGo()
    {
        for (Unit& unit : units)
        {
            unit.lastX = unit.x;
            unit.lastY = unit.y;
            float const goes = unit.moving ? unit.allowedSpeed * STEP_SECONDS : 0.0f;
            unit.x += goes * std::cos(unit.movePitch) * std::cos(unit.moveAngle);
            unit.y += goes * std::cos(unit.movePitch) * std::sin(unit.moveAngle);
            unit.z += goes * std::sin(unit.movePitch);
            unit.heightToBot = std::fabs(unit.z - in.bot.z);
        }
    }

    float To(Point3 const& at) const { return Length(Sub(at, At())); }
};

Entry PlaceIn(Point3 const& at, Span span, Kind kind, float range, Rank rank)
{
    Entry entry = PointEntry({at.x, at.y}, kind, range, rank);
    entry.z = at.z;
    entry.span = span;
    return entry;
}

Unit Swimmer(std::uint64_t id, Point3 const& at, float aggroReach, float band = NO_BAND_YARDS)
{
    Unit unit = Enemy(id, {at.x, at.y}, aggroReach).unit;
    unit.z = at.z;
    unit.bandYards = band;
    unit.allowedSpeed = SWIM_SPEED;
    return unit;
}

// ---- Water's invariants (INTERFACE.md §12) by the test's own numbers: what each entry asks is read from the step's
// input and measured in double, beside the rule's floats
struct Vec
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

using VecTrack = std::array<Vec, INTERVALS + 1>;

Vec Plus(Vec const& a, Vec const& b, double share = 1.0)
{
    return {a.x + share * b.x, a.y + share * b.y, a.z + share * b.z};
}

Vec Minus(Vec const& a, Vec const& b) { return Plus(a, b, -1.0); }
double Product(Vec const& a, Vec const& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double Size(Vec const& a) { return std::sqrt(Product(a, a)); }
Point3 Floats(Vec const& a) { return {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)}; }

constexpr double DEGREE = 6.283185307179586 / 360.0;
constexpr double WATER_EPS = 1e-3;  // yards: the two measures of a break differ by less; a border nearer is not judged

// One yard along a direction, by its bearing and its rise
Vec WaterWay(std::size_t c)
{
    if (c >= DIRECTIONS_IN_SPACE)
        return {};
    if (c >= STRAIGHT_UP)
        return {0.0, 0.0, c == STRAIGHT_UP ? 1.0 : -1.0};
    double const bearing =
        (c < DIRECTIONS ? 15.0 * static_cast<double>(c) : 45.0 * static_cast<double>(c % 8)) * DEGREE;
    double const rise = (c < DIRECTIONS ? 0.0 : c < SLANTS_DOWN ? 45.0 : -45.0) * DEGREE;
    return {std::cos(bearing) * std::cos(rise), std::sin(bearing) * std::cos(rise), std::sin(rise)};
}

// The angle between two directions, in degrees
double WaterTurn(std::size_t a, std::size_t b)
{
    return std::acos(std::clamp(Product(WaterWay(a), WaterWay(b)), -1.0, 1.0)) / DEGREE;
}

// Whether a flight's turn from one direction to another is a turn back (18 b): more than 90 degrees in space, as the
// tie measures a turn
bool WaterTurnsBack(std::size_t from, std::size_t to) { return WaterTurn(from, to) > 90.0 + EPS; }

bool IsWaterMove(int value) { return value >= 0 && value < static_cast<int>(DIRECTIONS_IN_SPACE); }

// One requirement of a step: an entry of the list, or a creature's keep-out as the test makes it
struct WaterAsk
{
    Entry entry;
    std::size_t index = 0;  // in the rule's order: the list, then the layer's own
    Unit const* unit = nullptr;
    Vec at;  // the point, or the offset from the unit
    double range = 0.0;
    double band = NO_BAND_YARDS;
    std::size_t rank = 0;
    std::size_t intervals = INTERVALS;
    bool within = false;
    bool fresh = false;    // the layer's own
    bool follows = false;  // its unit closes on the bot
    bool nowhere = false;  // a flight's within whose point leads nowhere (18)
};

// A step as the test reads it
struct WaterView
{
    Vec bot;  // at the ceiling, when it is found above
    double ceiling = 0.0;
    double speed = 0.0;
    bool canMove = false;
    bool flees = false;
    bool way = false;
    double seconds = HORIZON_SECONDS;  // the longest move: to a way's point
    std::size_t made = 0;              // the layer's own keep-outs
    std::vector<WaterAsk> asks;
    std::vector<Vec> homes;
};

// How much faster than standing the sum of the distances on the map from the homes grows, a yard along a way
double Growth(WaterView const& view, Vec const& way)
{
    double sum = 0.0;
    for (Vec const& home : view.homes)
    {
        double const x = view.bot.x - home.x;
        double const y = view.bot.y - home.y;
        double const yards = std::hypot(x, y);
        if (yards >= HOME_NEAR_YARDS)
            sum += (x * way.x + y * way.y) / yards;
    }
    return sum;
}

double HomesFrom(WaterView const& view, Vec const& at)
{
    double sum = 0.0;
    for (Vec const& home : view.homes)
        if (std::hypot(view.bot.x - home.x, view.bot.y - home.y) >= HOME_NEAR_YARDS)
            sum += std::hypot(at.x - home.x, at.y - home.y);
    return sum;
}

// A way between a place and an entry's anchor, as the entry measures it
Vec Measured(Entry const& entry, Vec way)
{
    if (entry.anchor == Anchor::Point && entry.span == Span::Map)
        way.z = 0.0;
    if (entry.anchor == Anchor::Point && entry.span == Span::Height)
        way.x = way.y = 0.0;
    return way;
}

// The bot's straight way to an entry's point, no higher than the ceiling
Vec LineOf(WaterView const& view, Entry const& entry)
{
    double const z = std::min<double>(entry.z, view.ceiling);
    return Measured(entry, Minus({entry.x, entry.y, z}, view.bot));
}

WaterView ViewOf(Input const& in)
{
    WaterView view;
    view.ceiling = in.ceiling;
    view.bot = {in.bot.x, in.bot.y, std::min(in.bot.z, in.ceiling)};
    view.speed = in.bot.speed;
    view.canMove = in.bot.canMove && !in.bot.carried && in.bot.speed > 0.0f;
    for (std::size_t e = 0; e < in.entryCount; ++e)
        if (Entry const& entry = in.entries[e]; entry.kind == Kind::AwayFrom)
        {
            view.flees = true;
            Unit const* const unit = entry.anchor == Anchor::Unit ? UnitOf(in, entry.unitId) : nullptr;
            view.homes.push_back(unit ? Vec{unit->x, unit->y, 0.0} : Vec{entry.x, entry.y, 0.0});
        }
    auto const add = [&](Entry const& entry, std::size_t index)
    {
        WaterAsk ask;
        ask.entry = entry;
        ask.index = index;
        ask.range = entry.range;
        ask.rank = std::min<std::size_t>(entry.rank, RANKS_MAX - 1);
        ask.within = entry.kind == Kind::Within;
        if (!ask.within)
        {
            ask.intervals = std::clamp<std::size_t>(entry.intervals, 1, INTERVALS);
            ask.band = entry.band;
        }
        ask.at = {entry.x, entry.y, entry.z};
        if (entry.anchor != Anchor::Point)
        {
            ask.unit = UnitOf(in, entry.unitId);
            if (!ask.unit)
                return;
            if (entry.late && in.chased && in.chased->id == entry.unitId)
                ask.unit = in.chased;
            double const ahead = entry.anchor == Anchor::Offset ? entry.x : 0.0;
            double const left = entry.anchor == Anchor::Offset ? entry.y : 0.0;
            double const c = std::cos(static_cast<double>(ask.unit->facing));
            double const s = std::sin(static_cast<double>(ask.unit->facing));
            ask.at = {c * ahead - s * left, s * ahead + c * left, 0.0};
            // An enemy that targets the bot closes on it; where the bot wants to be near it, only while it comes
            Unit const& unit = *ask.unit;
            Vec const to = Minus(view.bot, {unit.x, unit.y, unit.z});
            double const pitch = unit.movePitch;
            Vec const pace{std::cos(static_cast<double>(unit.moveAngle)) * std::cos(pitch),
                           std::sin(static_cast<double>(unit.moveAngle)) * std::cos(pitch), std::sin(pitch)};
            ask.follows = unit.targetsBot && unit.allowedSpeed > 0.0f &&
                          (!ask.within || (unit.moving && Product(to, pace) > 0.5 * Size(to)));
        }
        else if (entry.way && ask.within && !view.flees)
        {
            view.way = true;
            if (view.canMove)
                view.seconds = std::min(view.seconds, Size(LineOf(view, entry)) / view.speed);
        }
        bool const level = entry.anchor == Anchor::Point && entry.span == Span::Height;
        if (view.flees && ask.within && !level)
        {
            Vec to = ask.unit ? Plus({ask.unit->x, ask.unit->y, 0.0}, ask.at) : ask.at;
            to = {to.x - view.bot.x, to.y - view.bot.y, 0.0};
            double const yards = Size(to);
            ask.nowhere = yards < HOME_NEAR_YARDS || Growth(view, to) <= GAIN_TOLERANCE * yards;
        }
        view.asks.push_back(ask);
    };
    for (std::size_t e = 0; e < in.entryCount; ++e)
        if (in.entries[e].kind == Kind::FartherThan || in.entries[e].kind == Kind::Within)
            add(in.entries[e], e);
    for (std::size_t u = 0; u < in.unitCount; ++u)
    {
        Unit const& unit = in.units[u];
        if (unit.side != Side::Enemy || unit.aggroReach <= 0.0f || unit.targetsBot || unit.state != UnitState::Free ||
            (!unit.inSight && unit.unseenSeconds >= 1.0f))
            continue;
        bool dropped = false;
        std::uint8_t rank = NO_RANK;
        for (std::size_t e = 0; e < in.entryCount; ++e)
            if (Entry const& entry = in.entries[e]; entry.anchor == Anchor::Unit && entry.unitId == unit.id)
            {
                dropped = dropped || entry.kind == Kind::DefaultDrop;
                if (entry.kind == Kind::DefaultRank)
                    rank = std::min(rank, entry.rank);
            }
        if (dropped && rank == NO_RANK)
            continue;
        Entry own;
        own.anchor = Anchor::Unit;
        own.unitId = unit.id;
        own.kind = Kind::FartherThan;
        own.range = unit.aggroReach + (view.flees ? 0.0f : 3.0f) + in.bot.petYards;
        own.rank = rank == NO_RANK ? in.defaultRank : rank;
        own.intervals = view.flees ? 2 : INTERVALS;
        own.whole = view.flees && unit.attacksFromRange;
        own.band = unit.bandYards;
        add(own, in.entryCount + view.made++);
        view.asks.back().fresh = true;
    }
    return view;
}

// The bot's places along a direction for `stop` intervals, then standing, never above the ceiling
VecTrack Swum(WaterView const& view, std::size_t c, std::size_t stop = INTERVALS)
{
    VecTrack track;
    Vec const way = WaterWay(c);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        double const seconds = std::min(static_cast<double>(std::min(k, stop)) * INTERVAL_SECONDS, view.seconds);
        track[k] = Plus(view.bot, way, view.speed * seconds);
        track[k].z = std::min(track[k].z, view.ceiling);
    }
    return track;
}

// Which rule decides (§3): water's under the surface, and at it with a wish below and no flight
bool RuledByWater(Input const& in, bool swims, bool inBox)
{
    if (!swims || !inBox)
        return false;
    double const ceiling = in.ceiling;
    if (ceiling - in.bot.z > (in.memory.water ? 0.5 : 1.0))
        return true;
    bool wish = false;
    for (std::size_t e = 0; e < in.entryCount; ++e)
    {
        Entry const& entry = in.entries[e];
        if (entry.kind == Kind::AwayFrom)
            return false;
        if (entry.kind != Kind::Within)
            continue;
        if (entry.anchor == Anchor::Point)
        {
            wish = wish || (entry.span != Span::Map && ceiling - entry.z > 2.0) ||
                   (entry.span == Span::Space && entry.close);
            continue;
        }
        for (std::size_t u = 0; u < in.unitCount; ++u)
            if (in.units[u].id == entry.unitId)
                wish = wish || ceiling - (entry.late && in.chased ? in.chased->z : in.units[u].z) > 2.0;
    }
    return wish;
}

// Where an order in a direction ends in open water
Vec OrderEnd(WaterView const& view, std::size_t c)
{
    Vec end = Plus(view.bot, WaterWay(c), view.speed * std::min<double>(ORDER_SECONDS, view.seconds));
    end.z = std::min(end.z, view.ceiling);
    return end;
}

// ... and straight to a point, `stretch` yards an interval, no farther than it
VecTrack SwumTo(WaterView const& view, Vec const& line, double stretch)
{
    VecTrack track;
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        track[k] = Plus(view.bot, line, std::min(1.0, static_cast<double>(k) * stretch / Size(line)));
    return track;
}

// Where the anchor of a requirement is against the bot, at the ends of the horizon's intervals
VecTrack GapsOf(WaterAsk const& ask, VecTrack const& bot)
{
    VecTrack gaps;
    if (!ask.unit)
    {
        for (std::size_t k = 0; k <= INTERVALS; ++k)
            gaps[k] = Measured(ask.entry, Minus(ask.at, bot[k]));
        return gaps;
    }
    Unit const& unit = *ask.unit;
    double const stride = static_cast<double>(unit.allowedSpeed) * INTERVAL_SECONDS;
    double const pitch = unit.movePitch;
    double const level = unit.moving ? stride * std::cos(pitch) : 0.0;
    Vec const pace{level * std::cos(static_cast<double>(unit.moveAngle)),
                   level * std::sin(static_cast<double>(unit.moveAngle)), unit.moving ? stride * std::sin(pitch) : 0.0};
    Vec at{unit.x, unit.y, unit.z};
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        if (k && ask.follows)
        {
            Vec const to = Minus(bot[k], at);
            double const yards = Size(to);
            double const step = std::min(stride, std::max(0.0, yards - unit.closesTo));
            if (yards > 0.0)
                at = Plus(at, to, step / yards);
        }
        else if (k)
            at = Plus(at, pace);
        gaps[k] = Minus(Plus(at, ask.at), bot[k]);
    }
    return gaps;
}

// The part of a straight way from a to b inside a height band, as shares of it
struct BandPart
{
    double from = 0.0;
    double to = 1.0;
    bool any = true;
};

BandPart InBand(Vec const& a, Vec const& b, double band)
{
    BandPart part;
    double const rise = b.z - a.z;
    if (rise == 0.0)
        part.any = std::fabs(a.z) <= band;
    else
    {
        double const one = (-band - a.z) / rise;
        double const other = (band - a.z) / rise;
        part.from = std::max(0.0, std::min(one, other));
        part.to = std::min(1.0, std::max(one, other));
        part.any = part.from <= part.to;
    }
    return part;
}

// The nearest an anchor comes in its band on a way, its start counted; a large number where it stays out
double NearestOn(Vec const& a, Vec const& b, double band)
{
    BandPart const part = InBand(a, b, band);
    if (!part.any)
        return 1e9;
    Vec const way = Minus(b, a);
    double const length2 = Product(way, way);
    double const at = length2 > 0.0 ? std::clamp(-Product(a, way) / length2, part.from, part.to) : part.to;
    return Size(Plus(a, way, at));
}

struct Bounds
{
    double least = 0.0;
    double most = 0.0;
};

// One interval's depth (§6.3): of a within its farthest point, of a keep-out the nearest after its start, inside the
// band; the place where the way comes into the band is no start of the interval and counts. With `slack` every answer a
// thousandth of a yard to either side of a border would give
Bounds DepthIn(WaterAsk const& ask, Vec const& a, Vec const& b, double slack)
{
    if (ask.within)
    {
        double const depth = std::max(0.0, std::max(Size(a), Size(b)) - ask.range);
        return {depth, depth};
    }
    Bounds bounds{1e9, 0.0};
    auto const count = [&](double depth) { bounds = {std::min(bounds.least, depth), std::max(bounds.most, depth)}; };
    Vec const way = Minus(b, a);
    double const length2 = Product(way, way);
    double const inside = length2 > 0.0 ? -Product(a, way) / length2 : 0.0;
    for (double const border : {-slack, slack})
    {
        BandPart const part = InBand(a, b, ask.band + border);
        if (!part.any)
        {
            count(0.0);
            continue;
        }
        auto const take = [&](double share)
        {
            double const nearest = Size(Plus(a, way, share));
            double const range = ask.range + border;
            count(ask.entry.whole ? (nearest < range ? ask.range : 0.0) : std::max(0.0, range - nearest));
        };
        bool const enters = part.from > 0.0;
        take(enters ? std::clamp(inside, part.from, part.to) : inside > 0.0 && inside < part.to ? inside : part.to);
        if (slack == 0.0)
            break;
        if (inside > part.from - WATER_EPS && inside < part.to + WATER_EPS)
        {
            take(part.to);
            take(std::clamp(inside, part.from, part.to));
        }
    }
    return bounds;
}

// A requirement's break on a track: the mean over its intervals
Bounds BreakOf(WaterAsk const& ask, VecTrack const& bot, double slack = 0.0)
{
    VecTrack const gaps = GapsOf(ask, bot);
    Bounds sum;
    for (std::size_t k = 1; k <= ask.intervals; ++k)
    {
        Bounds const depth = DepthIn(ask, gaps[k - 1], gaps[k], slack);
        sum = {sum.least + depth.least, sum.most + depth.most};
    }
    double const intervals = static_cast<double>(ask.intervals);
    return {sum.least / intervals, sum.most / intervals};
}

// The options equal to the best, within the tolerance, at each of the first ranks
OptionFlags LeftAfter(OptionFlags equal, OptionBreaks const& breaks, std::uint8_t const* ranks, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        float best = std::numeric_limits<float>::max();
        for (Option o = 0; o < OPTIONS; ++o)
            if (equal[o])
                best = std::min(best, breaks[o][ranks[i]]);
        for (Option o = 0; o < OPTIONS; ++o)
            equal[o] = equal[o] && breaks[o][ranks[i]] <= best + Tolerance(best);
    }
    return equal;
}

// The last step CheckWater judged, for the invariants over several steps
struct WaterStep
{
    WaterView view;
    OutputAt<Point3> plain;  // what the rule decides with no point swum straight to
    OptionBreaks breaks{};
    OptionFlags walkable{};
    DirectionSet gaining;
    std::vector<std::uint8_t> ranks;
    bool straight = false;     // the decision is the way straight to a point
    int straightRefused = -1;  // the number of such a way the water refused
};

WaterStep waterStep;

// Every option's break at every rank. Where the rule's number is the test's own, but for float noise and the answers a
// border allows, it is the one compared from here on. False when one is not
bool JudgeBreaks(OutputAt<Point3> const& out)
{
    WaterStep& step = waterStep;
    WaterView const& view = step.view;
    std::array<bool, RANKS_MAX> has{};
    for (WaterAsk const& ask : view.asks)
        has[ask.rank] = true;
    for (std::size_t i = 0; i < out.prepared.rankCount; ++i)
        has[out.prepared.ranks[i]] = true;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
        if (has[r])
            step.ranks.push_back(static_cast<std::uint8_t>(r));
    bool same = true;
    for (std::size_t c = 0; c < CANDIDATES; ++c)
    {
        if (c != STANDING && c >= DIRECTIONS_IN_SPACE)
            continue;
        std::size_t const stops = c == STANDING ? 1 : STOPS;
        std::array<VecTrack, STOPS> tracks;
        for (std::size_t s = 0; s < stops; ++s)
            tracks[s] = Swum(view, c, s + 1);
        VecTrack const& whole = tracks[stops - 1];
        auto const sumOf = [&](std::size_t rank, std::size_t s, double slack)
        {
            Bounds sum;
            for (WaterAsk const& ask : view.asks)
                if (ask.rank == rank && !ask.nowhere)
                {
                    Bounds const one = BreakOf(ask, ask.within || view.way ? tracks[s] : whole, slack);
                    sum = {sum.least + one.least, sum.most + one.most};
                }
            return sum;
        };
        for (std::uint8_t const r : step.ranks)
        {
            std::array<float, STOPS> atOnce{};
            StopBreaks(out.prepared, c, r, atOnce.data());
            for (std::size_t s = 0; s < stops; ++s)
            {
                float& value = step.breaks[OptionOf(c, s)][r];
                value = atOnce[s];
                double const own = sumOf(r, s, 0.0).least;
                if (std::fabs(own - value) <= WATER_EPS)
                    continue;
                Bounds const bounds = sumOf(r, s, WATER_EPS);
                if (value >= bounds.least - WATER_EPS && value <= bounds.most + WATER_EPS)
                    continue;
                if (same && Traced())
                    std::printf("   invariant 72: candidate %zu stop %zu rank %u: %.4f, the rule %.4f\n", c, s + 1, r,
                                own, value);
                value = static_cast<float>(own);
                same = false;
            }
        }
    }
    return same;
}

// How deep a direction leads a flight into the circles of the creatures that do not fight it, in their bands, within
// the second it looks ahead. `slack` widens the circles and the bands
Depths WaterDepths(WaterView const& view, std::size_t c, double slack)
{
    Depths out;
    VecTrack const bot = Swum(view, c);
    for (WaterAsk const& ask : view.asks)
    {
        if (!ask.fresh)
            continue;
        VecTrack const gaps = GapsOf(ask, bot);
        double nearest = 1e9;
        for (std::size_t k = 1; k <= FLEE_INTERVALS; ++k)
            nearest = std::min(nearest, NearestOn(gaps[k - 1], gaps[k], ask.band + slack));
        float const depth = static_cast<float>(ask.range + slack - nearest);
        if (depth <= 0.0f)
            continue;
        (ask.unit->attacksFromRange ? out.caster : out.melee) += depth;
        out.deepest = std::max(out.deepest, depth);
        ++out.entered;
    }
    return out;
}

// 13, 14, 16, 17 and 18 (a) at a fleeing bot's step in water
template <typename Opens, typename Again>
void CheckWaterFlee(Input const& in, OutputAt<Point3> const& out, bool allClosed, Opens const& opens,
                    Again const& again)
{
    WaterStep const& step = waterStep;
    WaterView const& view = step.view;
    Decision const& d = out.decision;
    Decision const& pick = step.plain.decision;
    State const state = out.report.state;
    if (!view.canMove)
        Check(13, d.move == Move::None && state == (in.bot.carried ? State::Carried : State::CannotMove),
              "water: a fleeing bot that cannot move got an order");
    else
        Check(13, d.move == Move::Go || (d.move == Move::None && state == State::NoWay && allClosed),
              "water: a fleeing bot that can move stood");
    Check(13, state != State::NoWay || (d.move == Move::None && allClosed),
          "water: no way said while a direction was open");
    std::size_t const fresh = in.defaultRank;
    if (pick.move == Move::Go)
    {
        // What a rank above the keep-out asks (air) goes before it
        std::size_t const above = static_cast<std::size_t>(
            std::count_if(step.ranks.begin(), step.ranks.end(), [&](std::uint8_t rank) { return rank < fresh; }));
        OptionFlags const left = LeftAfter(step.walkable, step.breaks, step.ranks.data(), above);
        bool clear = false;
        bool clip = false;
        for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
        {
            bool any = false;
            for (std::size_t s = 0; s < STOPS; ++s)
                any = any || left[OptionOf(c, s)];
            if (!any)
                continue;
            Depths const depths = WaterDepths(view, c, WATER_EPS);
            clear = clear || depths.entered == 0;
            clip = clip || (depths.caster <= 0.0f && depths.melee <= CLIP_YARDS);
        }
        Depths const decided = WaterDepths(view, pick.candidate, -WATER_EPS);
        // With another entry at the keep-outs' rank the rule weighs the sum
        bool const alone = std::none_of(view.asks.begin(), view.asks.end(),
                                        [&](WaterAsk const& ask) { return !ask.fresh && ask.rank == fresh; });
        clear = clear && alone;
        clip = clip && alone;
        if (clear)
            Check(14, decided.deepest <= ENTERED_YARDS,
                  "water: a fleeing bot entered a circle in its band with a way out that enters none");
        if (clip)
            Check(16, decided.caster <= ENTERED_YARDS,
                  "water: a fleeing bot clipped a caster where a melee creature would do");
        // A heading whose water ends within the second is no way out, where the second is judged at all
        double const second = view.speed * FLEE_SECONDS;
        bool looks = false;
        bool unsure = false;
        for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
        {
            if (view.ceiling - view.bot.z < SURFACE_ROOM_YARDS && WaterWay(c).z > 0.0)
                continue;
            float const enters = step.breaks[OptionOf(c, 0)][fresh];
            looks = looks || enters > KEPT_YARDS + EPS;
            unsure = unsure || (enters > 0.0f && enters <= KEPT_YARDS + EPS);
        }
        if (alone && looks && !unsure && !opens(pick.candidate, second))
        {
            bool lasts = false;
            for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
                lasts = lasts ||
                        (!step.plain.closed.Has(c) && (!step.gaining.Any() || step.gaining.Has(c)) && opens(c, second));
            Check(16, !lasts, "water: a flight took a heading into a wall for its way out");
        }
    }
    if (d.move == Move::Go && step.gaining.Any())
    {
        Vec way = WaterWay(d.candidate);
        if (step.straight)
        {
            way = Minus({d.endX, d.endY, 0.0}, {view.bot.x, view.bot.y, 0.0});
            way = Plus({}, way, 1.0 / std::max(Size(way), 1e-9));
        }
        Vec const end = Plus(view.bot, way, view.speed * HORIZON_SECONDS);
        Check(17, Growth(view, way) > 0.0 && HomesFrom(view, end) >= HomesFrom(view, view.bot) - 1e-4,
              "water: the distance on the map from the homes shrinks where a direction gains");
    }
    for (WaterAsk const& ask : view.asks)
    {
        if (!ask.within)
            continue;
        Check(18, out.prepared.neutral[ask.index] == ask.nowhere,
              "water: a flight takes a level for a point behind it, or a point behind it for its way");
        if (!ask.nowhere)
            continue;
        std::vector<Entry> without(in.entries, in.entries + in.entryCount);
        without.erase(without.begin() + static_cast<std::ptrdiff_t>(ask.index));
        Input other = in;
        other.entries = without.data();
        other.entryCount = without.size();
        Decision const alone = Decide(other, again).decision;
        Check(18, alone.move == d.move && alone.candidate == d.candidate && alone.endZ == d.endZ,
              "water: a within whose point leads nowhere changed a flight's decision");
    }
}

// 5 and 6: every unit's predicted places, for a spread of the bot's directions
void CheckWaterPrediction(Input const& in)
{
    WaterView const& view = waterStep.view;
    bool slow = true;
    bool closes = true;
    bool anyChaser = false;
    for (std::size_t u = 0; u < in.unitCount; ++u)
        for (std::size_t const c : {std::size_t{0}, std::size_t{13}, std::size_t{25}, std::size_t{36}, STRAIGHT_UP,
                                    STRAIGHT_UP + 1, STANDING})
        {
            Unit const& unit = in.units[u];
            VecTrack const swum = Swum(view, c);
            std::array<Point3, INTERVALS + 1> bot;
            std::array<Point3, INTERVALS + 1> track;
            std::transform(swum.begin(), swum.end(), bot.begin(), Floats);
            UnitTrack(unit, bot.data(), track.data());
            float const stride = unit.allowedSpeed * INTERVAL_SECONDS;
            for (std::size_t k = 1; k <= INTERVALS; ++k)
            {
                slow = slow && Length(Sub(track[k], track[k - 1])) <= stride + EPS;
                if (!unit.targetsBot || unit.allowedSpeed <= 0.0f)
                    continue;
                anyChaser = true;
                float const before = Length(Sub(bot[k], track[k - 1]));
                float const expected = before > unit.closesTo ? std::max(unit.closesTo, before - stride) : before;
                closes = closes && std::fabs(Length(Sub(bot[k], track[k])) - expected) <= 0.01f;
            }
        }
    Check(5, slow, "water: a unit predicted faster than its allowed speed");
    if (anyChaser)
        Check(6, closes, "water: a unit that targets the bot is not predicted as closing on it in space");
}

// 9: what is said of each entry and of the creatures entered, against the decided movement
void CheckWaterReport(Input const& in, OutputAt<Point3> const& out, VecTrack const& bot)
{
    WaterView const& view = waterStep.view;
    Decision const& d = out.decision;
    bool ok = out.prepared.entryCount == in.entryCount + view.made;
    for (std::size_t e = 0; e < in.entryCount; ++e)
    {
        Entry const& entry = in.entries[e];
        EntryState const state = out.report.entries[e].state;
        if (entry.kind != Kind::FartherThan && entry.kind != Kind::Within)
            ok = ok && state == EntryState::Override;
        else if (entry.anchor != Anchor::Point && !UnitOf(in, entry.unitId))
            ok = ok && state == EntryState::NoAnchor;
    }
    std::size_t said = 0;
    for (WaterAsk const& ask : view.asks)
    {
        EntryReport const& r = out.report.entries[ask.index];
        VecTrack const gaps = GapsOf(ask, bot);
        auto const depthOf = [&](Vec const& gap, double slack)
        {
            if (ask.within)
                return Size(gap) - ask.range;
            return std::fabs(gap.z) <= ask.band + slack ? ask.range - Size(gap) : 0.0;
        };
        double const least = std::max(0.0, depthOf(gaps[0], -WATER_EPS));
        double const most = std::max(0.0, depthOf(gaps[0], WATER_EPS));
        if (r.state == EntryState::Broken)
        {
            ok = ok && r.yards >= least - 0.01 && r.yards <= most + 0.01;
            double const then = std::max(0.0, depthOf(gaps[1], -WATER_EPS));
            bool const border = least != most || then != std::max(0.0, depthOf(gaps[1], WATER_EPS));
            if (!border && std::fabs(then - least) > 2.0 * WATER_EPS)
                ok = ok && r.closing == (then < least);
        }
        else
        {
            ok = ok && (r.state == EntryState::Holds || r.state == EntryState::BreaksIn) &&
                 least <= KEPT_YARDS + WATER_EPS;
            auto const beyond = [&](double slack)
            {
                double deepest = -1e9;
                for (std::size_t k = 1; k <= INTERVALS; ++k)
                    deepest =
                        std::max(deepest, ask.within ? std::max(Size(gaps[k - 1]), Size(gaps[k])) - ask.range
                                                     : ask.range - NearestOn(gaps[k - 1], gaps[k], ask.band + slack));
                return deepest;
            };
            if (r.state == EntryState::Holds)
                ok = ok && beyond(-WATER_EPS) <= KEPT_YARDS + WATER_EPS;
            else
            {
                ok = ok && beyond(WATER_EPS) > KEPT_YARDS - WATER_EPS && r.seconds >= 0.0f &&
                     r.seconds <= HORIZON_SECONDS;
                auto const gapAt = [&](double seconds)
                {
                    double const intervals = seconds / INTERVAL_SECONDS;
                    std::size_t const k = std::min(static_cast<std::size_t>(intervals), INTERVALS - 1);
                    return Plus(gaps[k], Minus(gaps[k + 1], gaps[k]), intervals - static_cast<double>(k));
                };
                Vec const gap = gapAt(r.seconds);
                double const off = Size(gap) - ask.range;
                double const over = std::fabs(gap.z) - ask.band;
                ok = ok && (ask.within ? std::fabs(off) <= 0.02
                                       : off <= 0.02 && over <= 0.02 && std::max(off, over) >= -0.02);
                constexpr int SAMPLES = 16;
                for (int i = 0; i < SAMPLES; ++i)
                    ok = ok && depthOf(gapAt((r.seconds - 0.02) * i / SAMPLES), -0.02) <= 0.02;
            }
        }
        if (!ask.fresh || d.move != Move::Go)
            continue;
        double const near = NearestOn(gaps[0], gaps[1], ask.band + WATER_EPS);
        double const far = NearestOn(gaps[0], gaps[1], ask.band - WATER_EPS);
        if (said < out.report.enteredCount && out.report.entered[said].id == ask.unit->id)
        {
            Entered const& entered = out.report.entered[said++];
            ok = ok && ask.range - near > KEPT_YARDS - WATER_EPS && entered.yards >= near - 0.01 &&
                 entered.yards <= far + 0.01 && entered.casts == ask.unit->attacksFromRange;
        }
        else
            ok = ok && (ask.range - far <= KEPT_YARDS + WATER_EPS || out.report.enteredCount == ENTERED_MAX);
    }
    Check(9, ok && said == out.report.enteredCount,
          "water: a report disagrees with the world the step saw, in an entry's span and band");
}

// Every invariant of one step in water: `out` is the rule's answer, `log` what it asked of the water
void CheckWater(Pool const& pool, OutputAt<Point3> const& out, WaterLog const& log, std::size_t allocated)
{
    Input const& in = pool.in;
    Decision const& d = out.decision;
    WaterStep& step = waterStep;
    step = WaterStep{};
    std::uint32_t calls = 0;
    auto const again = [&](Point3 const& from, Point3 const& to)
    {
        ++calls;
        return pool.Water(from, to);
    };
    OutputAt<Point3> const twin = Decide(in, again);
    Check(11, SameOutput(out, twin) && calls == log.count, "water: the same inputs gave another decision");
    if (!in.entryCount)
    {
        Check(7, d.move == Move::None && out.report.state == State::Inactive && !log.count,
              "water: an empty list ordered or tested something");
        return;
    }
    if (in.bot.carried)
        Check(39, d.move == Move::None && out.report.state == State::Carried && !log.count,
              "water: a carried bot got an order or a stop");
    if (out.report.state == State::NoGround)
        return;
    bool const closeStated =
        std::any_of(in.entries, in.entries + in.entryCount, [](Entry const& e) { return e.close; });
    std::vector<Entry> open(in.entries, in.entries + in.entryCount);
    for (Entry& entry : open)
        entry.close = false;
    Input other = in;
    other.entries = open.data();
    step.plain = closeStated ? Decide(other, again) : out;
    Decision const& pick = step.plain.decision;
    step.view = ViewOf(in);
    WaterView const& view = step.view;
    Point3 const at = Floats(view.bot);
    double const stretch = view.speed * std::min<double>(ORDER_SECONDS, view.seconds);

    // 10
    std::uint32_t const extra = (out.looked ? 1 : 0) + out.fleeLooks + (closeStated ? 1 : 0);
    Check(10,
          !allocated && log.count == out.groundTests && out.fleeLooks <= DIRECTIONS_IN_SPACE &&
              out.groundTests <= DIRECTIONS_IN_SPACE + extra && out.groundTests <= out.refused + 1 + extra,
          "water: a step allocated, or tested more water than it ordered on");

    // The water's truth: what the rule refused is cut, or rises where there is no room
    auto const opens = [&](std::size_t c, double yards)
    {
        Vec end = Plus(view.bot, WaterWay(c), yards);
        end.z = std::min(end.z, view.ceiling);
        return Passes(pool.Water(at, Floats(end)), static_cast<float>(Size(Minus(end, view.bot))));
    };
    bool const atCeiling = view.ceiling - view.bot.z < SURFACE_ROOM_YARDS;
    DirectionSet const& closed = step.plain.closed;
    DirectionSet left;
    bool allClosed = true;
    for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
    {
        allClosed = allClosed && closed.Has(c);
        if (closed.Has(c))
            Check(2, (atCeiling && WaterWay(c).z > 0.0) || !opens(c, stretch), "water: an open direction was refused");
        else
        {
            left.Add(c);
            if (view.flees && Growth(view, WaterWay(c)) > GAIN_TOLERANCE)
                step.gaining.Add(c);
        }
        if (step.plain.endsSoon.Has(c))
            Check(2, view.flees && !opens(c, view.speed * FLEE_SECONDS),
                  "water: a direction open for a second was left out");
    }
    if (step.gaining.Any())
        left = step.gaining;
    if (left.Without(step.plain.endsSoon).Any())
        left = left.Without(step.plain.endsSoon);
    for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
        for (std::size_t s = 0; s < STOPS; ++s)
            step.walkable[OptionOf(c, s)] = view.canMove && left.Has(c);
    step.walkable[STANDING_OPTION] = !view.flees;

    // 72, and what else makes the numbers: 46 whose keep-outs, 60 and 66 which place of a unit, 62 and 64 a way's end
    bool const same = JudgeBreaks(out);
    Check(72, same, "water: a break is not the one in the entry's span and band, on a track under the ceiling");
    Check(46, out.prepared.entryCount == in.entryCount + view.made,
          "water: the keep-outs are not those of the free creatures in sight");
    for (WaterAsk const& ask : view.asks)
        if (ask.unit && !ask.fresh)
        {
            Unit const& used = UnitOfEntry(out.prepared, ask.index);
            Check(66, &used == ask.unit, "water: an entry has another place of its unit than it states");
            if (ask.within)
                Check(60, AnchorChases(ask.entry, used, at) == ask.follows,
                      "water: a reach waits for an enemy that does not come");
        }
    if (view.way)
    {
        Check(62, same, "water: with a way under the move a keep-out is not judged as far as the move goes");
        if (pick.move == Move::Go)
            Check(64, Length(Sub(Point3{pick.endX, pick.endY, pick.endZ}, at)) <= view.seconds * view.speed + EPS,
                  "water: a move goes past the way's point");
    }

    // 2, 3
    lastForcedOff = false;
    insideNow = false;
    if (pick.move != Move::None)
        CheckOrder(step.plain, step.walkable, step.breaks, step.ranks.data(), step.ranks.size(),
                   in.memory.lastDirection);

    // 58: straight to the point of the highest close within that is broken, where the water leads there and no rank
    // above it is worse off than by the pick
    WaterAsk const* close = nullptr;
    for (WaterAsk const& ask : view.asks)
        if (ask.within && ask.entry.close && !ask.unit && !ask.nowhere &&
            Size(LineOf(view, ask.entry)) > ask.range + KEPT_YARDS && (!close || ask.rank < close->rank))
            close = &ask;
    VecTrack track = Swum(view, pick.move == Move::Go ? pick.candidate : STANDING);
    if (close && view.canMove &&
        (view.flees || step.plain.groundTests < DIRECTIONS_IN_SPACE + (step.plain.looked ? 1 : 0)))
    {
        Vec const line = LineOf(view, close->entry);
        double const yards = std::min(Size(line), stretch);
        GroundAnswer const answer = pool.Water(at, Floats(Plus(view.bot, line, yards / Size(line))));
        bool const last = Size(line) < stretch + 1e-3;  // with a way under the move the stretch is the line itself
        bool goes = Passes(answer, static_cast<float>(last ? yards - RANK_TOLERANCE_YARDS : yards)) &&
                    answer.reached > REACH_SLACK_YARDS;
        if (!goes)
            step.straightRefused = static_cast<int>(NearestInSpace(Floats(line)));
        bool sure = std::fabs(Size(line) - close->range - KEPT_YARDS) > WATER_EPS;
        VecTrack const straight = SwumTo(view, line, stretch);
        for (std::uint8_t const r : step.ranks)
        {
            if (r >= close->rank)
                break;
            std::size_t const c = pick.move == Move::Go ? pick.candidate : STANDING;
            float best = step.breaks[OptionOf(c, 0)][r];
            for (std::size_t s = 1; s < STOPS && c != STANDING; ++s)
                best = std::min(best, step.breaks[OptionOf(c, s)][r]);
            Bounds sum;
            for (WaterAsk const& ask : view.asks)
                if (ask.rank == r && !ask.nowhere)
                {
                    Bounds const one = BreakOf(ask, straight, WATER_EPS);
                    sum = {sum.least + one.least, sum.most + one.most};
                }
            double const limit = best + Tolerance(best);
            goes = goes && sum.least <= limit;
            sure =
                sure && (sum.least > limit + WATER_EPS || sum.most <= limit - WATER_EPS || sum.most <= KEPT_YARDS / 2);
        }
        bool const went = d.move == Move::Go && std::fabs(d.endX - answer.endX) <= EPS &&
                          std::fabs(d.endY - answer.endY) <= EPS && std::fabs(d.endZ - answer.endZ) <= EPS;
        if (sure)
            Check(58, goes ? went : d.move == pick.move && d.candidate == pick.candidate && d.endZ == pick.endZ,
                  "water: a close point is not swum straight to, or though a higher rank is worse off");
        step.straight = went && goes;
        if (step.straight)
            track = straight;
    }

    // 1, 73
    if (d.move == Move::Go)
    {
        Vec const end{d.endX, d.endY, d.endZ};
        double const yards = Size(Minus(end, view.bot));
        bool tested = false;
        for (std::uint32_t i = 0; i < std::min<std::size_t>(log.count, log.asked.size()); ++i)
        {
            GroundAnswer const& answer = log.asked[i].answer;
            Point3 const& from = log.asked[i].from;
            tested = tested || (answer.status == Ground::Floor && answer.endX == d.endX && answer.endY == d.endY &&
                                answer.endZ == d.endZ && from.x == at.x && from.y == at.y && from.z == at.z);
        }
        Check(1,
              tested && end.z <= view.ceiling + 1e-4 && std::fabs(yards - d.yards) <= 2.0 * REACH_SLACK_YARDS &&
                  Passes(pool.Water(at, Floats(end)), static_cast<float>(yards)) &&
                  (step.straight || Size(Minus(end, track[1])) <= 2.0 * REACH_SLACK_YARDS),
              "water: an order for a line that is not open water to its end, under the ceiling");
        Check(73, yards >= SURFACE_ROOM_YARDS - EPS || step.straight || stretch < SURFACE_ROOM_YARDS,
              "water: an order leads nowhere");
    }
    if (view.flees)
        CheckWaterFlee(in, out, allClosed, opens, again);
    CheckWaterPrediction(in);
    CheckWaterReport(in, out, track);
}
// The directions: of one yard, none two nearer than 15 degrees, and no way farther than 26.5 from one
void CaseWaterDirections()
{
    currentCase = "water-directions";
    bool even = true;
    for (std::size_t a = 0; a < DIRECTIONS_IN_SPACE; ++a)
    {
        even = even && std::fabs(Length(DirectionIn<Point3>(a)) - 1.0f) < 1e-5f;
        even = even && (a >= DIRECTIONS || (Level(DirectionIn<Point3>(a)).x == Direction(a).x &&
                                            Level(DirectionIn<Point3>(a)).y == Direction(a).y));
        for (std::size_t b = 0; b < a; ++b)
            even = even && Dot(DirectionIn<Point3>(a), DirectionIn<Point3>(b)) < 0.966f;
    }
    Check(0, even, "water: the table holds no 42 directions apart, the first 24 land's");
    Generator gen(SEED);
    float least = 1.0f;
    for (int i = 0; i < 20000; ++i)
    {
        float const z = gen.Range(-1.0f, 1.0f);
        float const turn = gen.Range(0.0f, TWO_PI);
        float const level = std::sqrt(1.0f - z * z);
        Point3 const way{level * std::cos(turn), level * std::sin(turn), z};
        least = std::min(least, Dot(way, DirectionIn<Point3>(NearestInSpace(way))));
    }
    Check(0, least > std::cos(26.6f * TWO_PI / 360.0f),
          "water: a way is farther than 26.5 degrees from each direction");
}

void CaseWaterDive()
{
    currentCase = "water-dive";
    Pool pool({0.0f, 0.0f, 0.0f});
    pool.in.bot.facing = 1.0f;
    Point3 const goal{0.0f, 0.0f, -15.0f};
    pool.entries = {PlaceIn(goal, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    bool straight = true;
    Move last = Move::None;
    for (int step = 0; step < 25; ++step)
    {
        OutputAt<Point3> const out = pool.Swim();
        last = out.decision.move;
        straight = straight && out.groundTests <= 1 &&
                   (last == Move::Stand || (out.decision.candidate == 41 && out.decision.angle == 1.0f));
    }
    Check(0, straight, "water: a dive to a place below is not straight down with the facing kept");
    Check(0, last == Move::Stand && pool.To(goal) <= 1.0f + 0.95f, "water: a dive does not end at its place");

    // Below the bed there is no water: the bot comes no nearer than a stretch and is blocked
    pool.entries[0].z = BED - 10.0f;
    OutputAt<Point3> out;
    for (int step = 0; step < 60; ++step)
        out = pool.Swim();
    Check(0, out.decision.move == Move::Stand && out.refused > 0 && pool.in.bot.z > BED,
          "water: the bed does not stop a dive");
    pool.everywhere = Ground::Unknown;
    pool.in.memory = {};
    pool.in.bot.z = -20.0f;
    out = pool.Step();
    Check(0, out.decision.move == Move::Stand && out.report.state == State::Blocked,
          "water: an uncovered cell is swum into");
    pool.everywhere = Ground::NoFloor;
    out = pool.Step();
    Check(0, out.decision.move == Move::None && out.report.state == State::NoGround && out.groundTests == 1,
          "water: a bot outside of the boxes gets an order");
}

Entry Air() { return PlaceIn({}, Span::Height, Kind::Within, AIR_YARDS, Rank::FightHold); }

void CaseWaterRise()
{
    currentCase = "water-rise";
    Pool pool({3.0f, 4.0f, -0.3f});
    pool.entries = {Air()};
    OutputAt<Point3> out = pool.Step();
    Check(0,
          out.decision.move == Move::Go && DirectionIn<Point3>(out.decision.candidate).z > 0.0f && !out.decision.endZ,
          "water: a rise of 0.3 yd is not finished at the ceiling");
    pool.in.memory.lastDirection = 40;
    out = pool.Step();
    Check(0, out.decision.candidate == 40 && std::fabs(out.decision.yards - 0.3f) < EPS && !out.decision.endZ,
          "water: a rise goes on past the ceiling");
    pool.in.bot.z = -7.1f;
    for (int step = 0; step < 12; ++step)
        out = pool.Swim();
    Check(0, pool.in.bot.z == 0.0f && out.decision.move == Move::Stand && out.report.state == State::Held,
          "water: a rise does not end at the ceiling");
    // A wish above the water: at the ceiling nothing rises, and nothing cut it
    pool.entries = {PlaceIn({3.0f, 4.0f, 5.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    pool.in.bot.z = -0.05f;
    out = pool.Step();
    Check(0, out.decision.move == Move::Stand && out.report.state == State::Pressed && !out.refused && !out.groundTests,
          "water: a bot at the ceiling rises on, or counts as blocked");
    // ... but a way's corner above it, as the mesh has the surface, is swum to at the ceiling
    pool.entries = {PlaceIn({9.0f, 4.0f, 1.5f}, Span::Space, Kind::Within, WAY_AIM_YARDS, Rank::TestPlace)};
    pool.entries[0].close = true;
    out = pool.Step();
    Check(0, out.decision.move == Move::Go && out.decision.endX > 5.0f && out.decision.endZ <= 0.0f,
          "water: a corner above the ceiling is not swum to at it");
    // Found above the ceiling, it is at it
    pool.entries = {Air()};
    pool.in.bot.z = 1.5f;
    out = pool.Step();
    Check(0, out.decision.move == Move::Stand && out.report.state == State::Held && !out.groundTests,
          "water: a bot above the ceiling dives for air");
    pool.entries.push_back(PlaceIn({20.0f, 4.0f, 0.0f}, Span::Map, Kind::Within, 1.0f, Rank::TestPlace));
    out = pool.Swim();
    Check(0, out.decision.candidate == 0 && pool.in.bot.z == 0.0f,
          "water: a level step does not bring it to the ceiling");
}

// How deep the bot is in the default keep-out of a creature, by the test's own numbers
float DeepIn(Pool const& pool, Unit const& unit, float margin)
{
    Point3 const gap = Sub(Point3{unit.x, unit.y, unit.z}, pool.At());
    if (std::fabs(gap.z) > unit.bandYards)
        return 0.0f;
    return std::max(0.0f, unit.aggroReach + margin - std::sqrt(gap.x * gap.x + gap.y * gap.y + gap.z * gap.z));
}

void CaseWaterBand()
{
    currentCase = "water-band";
    for (float const band : {5.0f, 10.0f, NO_BAND_YARDS})  // 8 yd over a creature on the bed
    {
        Pool pool({0.0f, 0.0f, -32.0f});
        Point3 const goal{40.0f, 0.0f, -32.0f};
        pool.units = {Swimmer(1, {20.0f, 0.0f, BED}, 12.0f, band)};
        pool.units[0].heightToBot = 8.0f;
        pool.entries = {PlaceIn(goal, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
        bool straight = true;
        float deepest = 0.0f;
        for (int step = 0; step < 90; ++step)
        {
            pool.Swim();
            straight = straight && pool.in.bot.y == 0.0f && pool.in.bot.z == -32.0f;
            deepest = std::max(deepest, DeepIn(pool, pool.units[0], AGGRO_MARGIN_YARDS));
        }
        Check(0, pool.To(goal) <= 2.5f, "water: the bot does not come past a creature on the bed");
        Check(0, straight == (band == 5.0f), "water: a creature is swum over exactly where its band allows it");
        Check(0, deepest <= RANK_TOLERANCE_YARDS + 0.05f, "water: a keep-out was entered");
    }
    // A dive whose straight line enters the band
    Pool pool({0.0f, 0.0f, -2.0f});
    Point3 const goal{24.0f, 0.0f, -20.0f};
    pool.units = {Swimmer(1, {12.0f, 0.0f, -20.0f}, 6.0f, 5.0f)};
    pool.units[0].heightToBot = 18.0f;
    pool.entries = {PlaceIn(goal, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    float deepest = 0.0f;
    for (int step = 0; step < 60; ++step)
    {
        pool.Swim();
        deepest = std::max(deepest, DeepIn(pool, pool.units[0], AGGRO_MARGIN_YARDS));
    }
    Check(0, pool.To(goal) <= 2.5f && deepest <= RANK_TOLERANCE_YARDS + 0.05f,
          "water: a dive into a creature's band does not go round it");
    // Out of sight past the lapse it has none, as on land
    pool.units[0].inSight = false;
    pool.units[0].unseenSeconds = SIGHT_LAPSE_SECONDS;
    Check(0, pool.Step().prepared.entryCount == 1, "water: a creature out of sight keeps its keep-out");
}

void CaseWaterAir()
{
    currentCase = "water-air";
    // The air's level, while the fight goes on along the surface
    Pool pool({0.0f, 0.0f, -6.0f});
    pool.units = {Swimmer(1, {15.0f, 0.0f, -8.0f}, 0.0f)};
    pool.units[0].moving = true;
    pool.units[0].allowedSpeed = 2.0f;
    pool.entries = {Air(), UnitEntry(1, Kind::Within, 12.0f, Rank::TestBand)};
    bool up = true;
    for (int step = 0; step < 75; ++step)
    {
        pool.Swim();
        up = up && (step < 12 || pool.in.bot.z >= -AIR_YARDS);
    }
    Check(0, up, "water: the bot leaves the air before it is told");
    Check(0, pool.To({pool.units[0].x, pool.units[0].y, pool.units[0].z}) < 13.5f && pool.in.bot.x > 20.0f,
          "water: the air pins the bot to one spot");

    // Under a roof: its edge, then up
    Pool roofed({0.0f, 0.0f, -9.0f});
    roofed.blocks = {{{-10.0f, -30.0f, -6.0f}, {10.0f, 30.0f, -3.0f}}};
    std::array<Point3, 2> const corners{Point3{12.0f, 1.0f, -8.0f}, Point3{12.0f, 1.0f, 0.0f}};
    std::size_t corner = 0;
    bool open = true;
    for (int step = 0; step < 40 && corner < corners.size(); ++step)
    {
        roofed.entries = {PlaceIn(corners[corner], Span::Space, Kind::Within, 0.5f, Rank::FightHold)};
        roofed.entries[0].close = true;
        roofed.Swim();
        Point3 const at = roofed.At();
        open = open && !(at.x < 10.0f && at.z > -6.0f);
        corner += roofed.To(corners[corner]) <= 0.5f + EPS ? 1 : 0;
    }
    Check(0, open && corner == corners.size() && roofed.in.bot.z >= -0.5f - EPS,
          "water: two corners do not bring the bot to the air beside a roof");
}

// Invariant 15's two creatures and a bot that flees: on land it passes between them, in water it goes over or under
void CaseWaterBetween()
{
    currentCase = "water-between";
    Pool pool({0.0f, 0.0f, -15.0f});
    pool.units = {Swimmer(1, {12.0f, 6.0f, -15.0f}, 8.0f), Swimmer(2, {12.0f, -6.0f, -15.0f}, 8.0f)};
    pool.entries = {PointEntry({-12.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome)};
    float deepest = 0.0f;
    bool goes = true;
    for (int step = 0; step < 60; ++step)
    {
        goes = pool.Swim().decision.move == Move::Go && goes;
        for (Unit const& unit : pool.units)
            deepest = std::max(deepest, DeepIn(pool, unit, 0.0f));
    }
    Check(0, deepest <= RANK_TOLERANCE_YARDS, "water: one of two creatures at the bot's height is entered");
    Check(0, goes && pool.in.bot.x > 24.0f, "water: two creatures at the bot's height stop a flight");
}

void CaseWaterUnits()
{
    currentCase = "water-units";
    // It climbs from 10 yd below a bot that cannot move: 3 yd off after 7 yd
    Pool pool({8.0f, 0.0f, -10.0f});
    pool.in.bot.canMove = false;
    pool.units = {Swimmer(1, {8.0f, 0.0f, -20.0f}, 0.0f)};
    pool.units[0].moving = true;
    pool.units[0].movePitch = TWO_PI / 4.0f;
    pool.entries = {UnitEntry(1, Kind::FartherThan, 3.0f, Rank::TestKeepOut)};
    EntryReport report = pool.Step().report.entries[0];
    Check(0, report.state == EntryState::BreaksIn && std::fabs(report.seconds - 7.0f / SWIM_SPEED) < 0.01f,
          "water: a unit that climbs is not foreseen");
    pool.units[0].movePitch = 0.0f;
    Check(0, pool.Step().report.entries[0].state == EntryState::Holds, "water: a unit that swims level climbs");
    // ... a chaser closes in space, whatever its move is
    pool.units[0].targetsBot = true;
    pool.units[0].closesTo = 2.0f;
    report = pool.Step().report.entries[0];
    Check(0, report.state == EntryState::BreaksIn && std::fabs(report.seconds - 7.0f / SWIM_SPEED) < 0.01f,
          "water: a chaser does not close in height");
    // A default keep-out breaks where the band is entered inside its circle: 4 yd of 10 climbed
    pool.units[0].targetsBot = false;
    pool.units[0].movePitch = TWO_PI / 4.0f;
    pool.units[0].aggroReach = 12.0f;
    pool.units[0].bandYards = 6.0f;
    report = pool.Step().report.entries[1];
    Check(0, report.state == EntryState::BreaksIn && std::fabs(report.seconds - 4.0f / SWIM_SPEED) < 0.01f,
          "water: a band is not entered when the creature reaches it");

    // A fire without a height is a post through all of them, one with a height is not
    for (Span const span : {Span::Map, Span::Space})
    {
        Pool fire({0.0f, 0.0f, -20.0f});
        Point3 const goal{20.0f, 0.0f, -20.0f};
        fire.entries = {PlaceIn({10.0f, 0.0f, 0.0f}, span, Kind::FartherThan, 4.0f, Rank::FightDanger),
                        PlaceIn(goal, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
        float nearest = 1000.0f;
        for (int step = 0; step < 50; ++step)
        {
            fire.Swim();
            nearest = std::min(nearest, Length(Sub(Level(fire.At()), Point{10.0f, 0.0f})));
        }
        Check(0, fire.To(goal) <= 2.5f, "water: the bot does not come past a fire");
        Check(0, span == Span::Map ? nearest >= 3.7f : nearest < 0.6f,
              "water: a fire without a height is no post, or one with a height is");
    }
}

// A heading east, 0.4 s old: to the slant beside it at once, straight down later
void CaseWaterCommitment()
{
    currentCase = "water-commitment";
    Pool pool({0.0f, 0.0f, -15.0f});
    pool.in.commitMs = COMMIT_PLAY_MS;
    pool.in.memory.started = true;
    pool.in.memory.lastDirection = 0;
    pool.in.memory.headedAtMs = pool.in.nowMs - 400;
    pool.entries = {PlaceIn({15.0f, 0.0f, -30.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    OutputAt<Point3> out = pool.Step();
    Check(0, !out.committed && out.decision.candidate == 32, "water: a turn to the next slant waits");
    pool.entries[0].x = 0.0f;
    out = pool.Step();
    Check(0, out.committed && out.decision.candidate == 0, "water: a turn straight down does not wait");
    pool.entries[0] = PlaceIn({0.0f, 40.0f, -15.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace);
    // ... but not into a creature that is under the way, inside its band
    pool.units = {Swimmer(1, {6.0f, 0.0f, -21.0f}, 8.0f, 5.0f)};
    Check(0, pool.Step().committed, "water: a creature out of its band ends a heading");
    pool.units[0].bandYards = 7.0f;
    Check(0, !pool.Step().committed, "water: a heading is kept into a fresh creature's circle");
    // ... nor into one that comes up from below
    pool.units = {Swimmer(1, {3.0f, 0.0f, -25.0f}, 8.0f)};
    Check(0, pool.Step().committed, "water: a creature far below ends a heading");
    pool.units[0].moving = true;
    pool.units[0].movePitch = TWO_PI / 4.0f;
    Check(0, !pool.Step().committed, "water: a heading is kept into the circle of a creature that comes up");
    // ... nor on a slant into harmful ground of no known height, a post
    pool.units.clear();
    pool.in.memory.lastDirection = SLANTS_DOWN;
    pool.entries.push_back(PlaceIn({6.0f, 0.0f, 0.0f}, Span::Map, Kind::FartherThan, 3.8f, Rank::FightDanger));
    Check(0, pool.Step().committed, "water: harmful ground beside the way ends a heading");
    pool.entries.back().range = 4.2f;
    Check(0, !pool.Step().committed, "water: a slant is kept into harmful ground of no known height");
}

// One step of a play
struct ShorePlayed
{
    bool water = false;
    std::uint8_t last = NO_DIRECTION;  // as the rule that decided was handed it
    Decision decision;
    Report report;
    DirectionSet closed;
};

struct Shore;
void CheckPlay(Shore& shore, ShorePlayed const& now, Memory const& handed, std::uint32_t nowMs);

// What the invariants over the steps of a play look back at (CheckPlay)
struct WaterPast
{
    int steps = 0;
    std::array<int, 2> moves{{-2, -2}};
    std::array<bool, 2> under{};  // whose the last two steps were
    DirectionSet closed;          // the last step's: what the row is told, and with a point's straight way
    DirectionSet refused;
    bool forcedOff = false;
    bool inside = false;
    bool wobbled = false;
    bool crossed = false;  // the return over a change of rule is used up
    bool ended = false;    // the heading met something, or may have
    bool endedBefore = false;
    int reasoned = 0;
    Swings swings;
    int changes = 0;
    int turnFrom = -1;  // 18 (b): as Run's
    int turnLeft = 0;
    std::size_t turnCause = TURN_NONE;
    std::uint32_t headedAt = 0;
    ProgressOracle oracle;
};

// A pool and the mesh over it: the surface is floor, joined to the tops of the piers. The bot goes through both rules
// as the caller takes it (§3)
struct Shore : Pool
{
    using Played = ShorePlayed;
    using Pool::Pool;

    // A unit of the step decided last, where it was then: the units have gone on since
    Unit const& AsDecided(Unit const* unit) const
    {
        std::less_equal<> const before;
        return before(units.data(), unit) && before(unit + 1, units.data() + units.size())
                   ? decidedOn[static_cast<std::size_t>(unit - units.data())]
                   : *unit;
    }

    std::vector<Block> piers;  // each also a block
    int changes = 0;           // of the deciding rule
    int returns = 0;           // the moves went A, B, A under one rule, unforced
    std::array<Played, 2> before;
    int played = 0;
    float rise = 0.0f;    // how far above the ceiling the mesh has the surface
    bool judged = false;  // CheckPlay looks at each step
    bool still = false;   // nothing but the bot moves
    WaterPast past;

    Block const* PierAt(float x, float y) const
    {
        for (Block const& pier : piers)
            if (x > pier.low.x && x < pier.high.x && y > pier.low.y && y < pier.high.y)
                return &pier;
        return nullptr;
    }

    Played Go()
    {
        Block const* const under = PierAt(in.bot.x, in.bot.y);
        bool const swims = !under || in.bot.z < under->low.z;
        bool inBox = swims;
        for (Block const& block : uncovered)
            inBox = inBox && !(in.bot.x > block.low.x && in.bot.x < block.high.x && in.bot.y > block.low.y &&
                               in.bot.y < block.high.y && std::min(in.bot.z, in.ceiling) > block.low.z &&
                               std::min(in.bot.z, in.ceiling) < block.high.z);
        decidedOn = units;
        decidedAt = in.bot;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = entries.size();
        Played now;
        now.water = WaterDecides(in, swims, inBox);
        Check(74, now.water == RuledByWater(in, swims, inBox),
              "water: the rule that decides is not the one the place, a wish and a flight name");
        changes += in.memory.started && now.water != in.memory.water ? 1 : 0;
        if (now.water)
        {
            Memory const handed = in.memory;
            std::uint32_t const nowMs = in.nowMs;
            now.last = in.memory.lastDirection;
            OutputAt<Point3> const out = Swim();
            now.decision = out.decision;
            now.report = out.report;
            now.closed = out.closed;
            if (judged)
            {
                if (now.decision.move == Move::Go)
                    in.bot.facing = now.decision.angle;
                Check(8, past.oracle.Step(out, nowMs) == out.report.noProgress,
                      "water: no progress not said, or said without cause");
                CheckPlay(*this, now, handed, nowMs);
            }
        }
        else
        {
            in.memory = MemoryForLand(in.memory);
            Memory const handed = in.memory;
            std::uint32_t const nowMs = in.nowMs;
            now.last = in.memory.lastDirection;
            std::vector<Entry> known;
            std::copy_if(entries.begin(), entries.end(), std::back_inserter(known),
                         [](Entry const& entry) { return entry.span != Span::Height; });
            in.entries = known.data();
            in.entryCount = known.size();
            auto const floor = [this](float angle, float yards)
            {
                float const x = in.bot.x + yards * std::cos(angle);
                float const y = in.bot.y + yards * std::sin(angle);
                return GroundAnswer{Ground::Floor, yards, x, y, Floor(x, y)};
            };
            Output const out = Decide(in, floor);
            now.decision = out.decision;
            now.report = out.report;
            Check(
                19,
                out.decision.move != Move::Go ||
                    (out.decision.candidate < DIRECTIONS && out.decision.yards >= in.bot.speed * ORDER_SECONDS - EPS) ||
                    out.decision.last || out.prepared.moveSeconds < ORDER_SECONDS,
                "water: on the surface a bot goes another way than on land");
            if (judged)
            {
                // 2 and 3 are the pick's: what the rule decides with no point swum straight to
                std::vector<Entry> plain = known;
                for (Entry& entry : plain)
                    entry.close = false;
                Input pick = in;
                pick.memory = handed;
                pick.entries = plain.data();
                refusedNow = {};
                CheckRanks(World(1), Decide(pick, floor), now.last);
                Check(8, past.oracle.Step(out, nowMs) == out.report.noProgress,
                      "water: no progress not said, or said without cause, on the surface");
            }
            in.memory = out.memory;
            in.nowMs += STEP_MS;
            if (out.decision.move == Move::Go)
            {
                float const yards = std::min(out.decision.yards, in.bot.speed * STEP_SECONDS);
                in.bot.x += yards * std::cos(out.decision.angle);
                in.bot.y += yards * std::sin(out.decision.angle);
            }
            in.bot.z = Floor(in.bot.x, in.bot.y);
            UnitsGo();
            if (judged)
            {
                if (now.decision.move == Move::Go)
                    in.bot.facing = now.decision.angle;
                CheckPlay(*this, now, handed, nowMs);
            }
        }
        Check(74, now.water || now.last == NO_DIRECTION || now.last < DIRECTIONS,
              "water: the land rule was handed a slant");
        if (played > 1 && before[0].water == now.water && before[1].water == now.water)
            returns += Wobbles(MoveOf(before[0].decision), MoveOf(before[1].decision), MoveOf(now.decision),
                               before[1].closed, now.closed);
        before = {before[1], now};
        ++played;
        return now;
    }

    float Floor(float x, float y) const
    {
        Block const* const pier = PierAt(x, y);
        return pier ? pier->high.z : in.ceiling + rise;
    }

    // The sum of the distances on the map from the homes the bot flees from
    float Homes() const
    {
        float sum = 0.0f;
        for (Entry const& entry : entries)
            if (entry.kind == Kind::AwayFrom)
                sum += std::hypot(in.bot.x - entry.x, in.bot.y - entry.y);
        return sum;
    }
};

// ---- Generated worlds of water: a bed, blocks, a shore, piers, one to five units at any height
constexpr std::uint32_t WATER_SEED = 20261229;
constexpr int WATER_WORLDS = 700;  // of a fight, and as many of a flight
constexpr int WATER_ROOM_WORLDS = 60;
constexpr int WATER_MUTANT_WORLDS = 700;  // at most: it ends with the world that catches the wrong rule
constexpr int WATER_STEPS = 60;

// What the plays came to
struct WaterCount
{
    long worlds = 0;
    long still = 0;
    long steps = 0;
    long under = 0;     // steps of the water rule
    long crossed = 0;   // still worlds whose deciding rule changed
    long straight = 0;  // steps straight to a point
    long noWay = 0;
    long committed = 0;
    std::array<long, 6> returns{};  // invariant 4 in still worlds, by what excused it (WATER_RETURNS)
    std::array<long, TURN_CAUSES> turns{};
    std::array<long, TURN_CAUSES> turnReturns{};
};

constexpr std::array<char const*, 6> WATER_RETURNS{
    "the water forced",      "a kept rank forced",    "getting out of what every option breaks",
    "over a change of rule", "beside a kept heading", "after a heading ended"};

WaterCount waterCount;

// What a kept heading meets within COMMIT_LOOK_SECONDS, by samples, in space and in the bands. 1 something, 0 nothing,
// -1 too near a border to say (MeetsAhead's, in water)
int MeetsInWater(Shore const& shore, std::size_t heading)
{
    constexpr int SAMPLES = 120;
    WaterView const& view = waterStep.view;
    Vec const way = WaterWay(heading);
    if (view.ceiling - view.bot.z < SURFACE_ROOM_YARDS && way.z > 0.0)
        return 1;
    auto const placeAt = [&](double share)
    {
        Vec at = Plus(view.bot, way, share * view.speed * std::min<double>(COMMIT_LOOK_SECONDS, view.seconds));
        at.z = std::min(at.z, view.ceiling);
        return at;
    };
    Vec const end = placeAt(1.0);
    if (!Passes(shore.Water(Floats(view.bot), Floats(end)), static_cast<float>(Size(Minus(end, view.bot)))))
        return 1;
    int met = 0;
    for (WaterAsk const& ask : view.asks)
    {
        bool const danger = ask.rank == RankOf(Rank::FightDanger);
        if (ask.within || (!danger && !ask.fresh))
            continue;
        double const range = danger ? ask.range : shore.AsDecided(ask.unit).aggroReach + shore.in.bot.petYards;
        Vec from = ask.at;
        Vec pace;
        if (ask.unit)
        {
            Unit const& unit = shore.AsDecided(ask.unit);
            from = Plus({unit.x, unit.y, unit.z}, ask.at);
            double const pitch = unit.movePitch;
            double const speed = unit.moving ? unit.allowedSpeed : 0.0;
            pace = {speed * std::cos(pitch) * std::cos(static_cast<double>(unit.moveAngle)),
                    speed * std::cos(pitch) * std::sin(static_cast<double>(unit.moveAngle)), speed * std::sin(pitch)};
        }
        Vec const now = Measured(ask.entry, Minus(from, view.bot));
        double surely = 1e9;
        double maybe = 1e9;
        for (int i = 0; i <= SAMPLES; ++i)
        {
            double const share = static_cast<double>(i) / SAMPLES;
            Vec const gap = Measured(ask.entry, Minus(Plus(from, pace, share * COMMIT_LOOK_SECONDS), placeAt(share)));
            if (std::fabs(gap.z) <= ask.band - COMMIT_EPS)
                surely = std::min(surely, Size(gap));
            if (std::fabs(gap.z) <= ask.band + COMMIT_EPS)
                maybe = std::min(maybe, Size(gap));
        }
        bool const nearer = danger || std::fabs(now.z) > ask.band + COMMIT_EPS || surely < Size(now) - COMMIT_EPS;
        if (surely < range - COMMIT_EPS && nearer)
            return 1;
        if (maybe < range + COMMIT_EPS)
            met = -1;
    }
    return met;
}

// 18 (b) in water: why a flight left `held` for a direction more than 90 degrees from it (TurnCauseOf's)
std::size_t WaterTurnCause(std::size_t held, std::size_t fresh)
{
    WaterStep const& step = waterStep;
    if (step.plain.closed.Has(held))
        return TURN_GROUND;
    if (step.gaining.Any() && !step.gaining.Has(held))
        return TURN_FILTER;
    if (!step.walkable[OptionOf(held, 0)])
        return TURN_GROUND;
    for (std::size_t i = 1; i <= step.ranks.size(); ++i)
    {
        OptionFlags const left = LeftAfter(step.walkable, step.breaks, step.ranks.data(), i);
        bool near = false;
        for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
            for (std::size_t s = 0; s < STOPS; ++s)
                near = near || (left[OptionOf(c, s)] && !WaterTurnsBack(held, c));
        std::size_t const rank = step.ranks[i - 1];
        if (!near)
            return rank == fresh                       ? TURN_KEEP_OUT
                   : rank == RankOf(Rank::FlightReach) ? TURN_REACH
                   : rank == RankOf(Rank::FlightTrail) ? TURN_TRAIL
                                                       : TURN_OTHER;
    }
    return TURN_NONE;
}

// The invariants over the steps of a play, after each of them: 4, 8, 18 (b), 65 and 74
void CheckPlay(Shore& shore, ShorePlayed const& now, Memory const& handed, std::uint32_t nowMs)
{
    WaterPast& past = shore.past;
    WaterStep const& step = waterStep;
    Input const& in = shore.in;
    int const value = MoveValue(now.decision);
    int const before = past.moves[1];
    bool const judged = now.water && in.entryCount;
    ++waterCount.steps;
    waterCount.under += now.water;
    waterCount.straight += judged && step.straight;
    waterCount.noWay += now.report.state == State::NoWay;

    // 65: a turn of more than 50 degrees waits, unless the heading meets something
    int const last = handed.lastDirection == NO_DIRECTION ? -1 : handed.lastDirection;
    auto const turnsFar = [&](int to)
    {
        return now.water ? WaterTurn(static_cast<std::size_t>(last), static_cast<std::size_t>(to)) > 50.0
                         : StepsApart(static_cast<std::size_t>(last), static_cast<std::size_t>(to)) > COMMIT_FREE_STEPS;
    };
    if (judged && in.commitMs && last >= 0 && !in.bot.carried)
    {
        bool const young = nowMs - past.headedAt < in.commitMs;
        int const met = MeetsInWater(shore, static_cast<std::size_t>(last));
        past.ended = met != 0;
        Decision const& pick = step.plain.decision;
        if (step.plain.committed)
        {
            ++waterCount.committed;
            Check(65, young && met != 1 && pick.move == Move::Go && pick.candidate == last && !step.view.flees,
                  "water: a heading was kept past its time, into something it meets, or by a fleeing bot");
            // The turn it kept from: what the rule wants with no commitment, where only what the step found closed is
            std::vector<Entry> open(in.entries, in.entries + in.entryCount);
            for (Entry& entry : open)
                entry.close = false;
            Input free = in;
            free.memory = handed;
            free.nowMs = nowMs;
            free.bot = shore.decidedAt;
            free.units = shore.decidedOn.data();
            free.commitMs = 0;
            free.entries = open.data();
            Decision const wanted =
                Decide(free,
                       [&](Point3 const& from, Point3 const& to)
                       {
                           bool closed = false;
                           for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
                               closed = closed || (step.plain.closed.Has(c) &&
                                                   Size(Minus({to.x, to.y, to.z}, OrderEnd(step.view, c))) < WATER_EPS);
                           return GroundAnswer{Ground::Floor, closed ? 0.0f : Length(Sub(to, from)), to.x, to.y, to.z};
                       })
                    .decision;
            Check(65, wanted.move == Move::Go && turnsFar(wanted.candidate),
                  "water: a heading was kept from standing, or from a turn that is free");
        }
        else if (pick.move == Move::Go && turnsFar(pick.candidate) && !step.view.flees)
            Check(65, !young || met != 0, "water: a heading was given up inside its time and met nothing");
    }
    else
        past.ended = !now.water && in.commitMs && last >= 0;
    if (now.decision.move == Move::Go && (last < 0 || turnsFar(now.decision.candidate)))
        past.headedAt = nowMs;

    // 18 (b): whether the last turn came back within 90 degrees of the direction it left, inside RETURN_STEPS steps
    if (past.turnLeft > 0)
    {
        --past.turnLeft;
        if (now.decision.move == Move::Go &&
            !WaterTurnsBack(static_cast<std::size_t>(past.turnFrom), now.decision.candidate))
        {
            ++waterCount.turnReturns[past.turnCause];
            past.turnLeft = 0;
        }
    }
    // ... and the turns, of a flight nothing carried in between
    if (judged && step.view.flees && last >= 0 && step.plain.decision.move == Move::Go && !step.straight &&
        IsWaterMove(before) && WaterTurnsBack(static_cast<std::size_t>(before), step.plain.decision.candidate))
    {
        std::size_t const cause = WaterTurnCause(static_cast<std::size_t>(before), in.defaultRank);
        ++waterCount.turns[cause];
        Check(18, cause != TURN_NONE, "water: a flight turned more than 90 degrees with no cause above its direction");
        past.turnFrom = before;
        past.turnLeft = RETURN_STEPS;
        past.turnCause = cause;
    }

    // 74
    bool const changes = past.steps && now.water != past.under[1];
    past.changes += changes;
    if (shore.still)
        Check(74, past.changes <= 1, "water: the deciding rule changed twice in a world that stands still");

    // 4. The step without order of a bot that is carried is none of the layer's (AT.8)
    if (in.bot.carried)
        return;
    bool const alternates = past.moves[0] != -2 && past.moves[0] != before && past.moves[0] == value;
    DirectionSet refused = now.closed;
    Check(4,
          Wobbles(AsMove(past.moves[0]), AsMove(before), AsMove(value), past.closed, now.closed) ==
              (alternates && !((IsWaterMove(before) && refused.Has(static_cast<std::size_t>(before))) ||
                               (IsWaterMove(value) && past.closed.Has(static_cast<std::size_t>(value))))),
          "water: the wobble row's test differs from invariant 4's");
    // ... to which the way straight to a point counts, by its number
    if (judged && step.straightRefused >= 0)
        refused.Add(static_cast<std::size_t>(step.straightRefused));
    if (!insideNow)
        past.wobbled = false;
    // A creature that hunts the bot is forecast to come: where it stands still all the same, as in every flight here,
    // the world is none that stands still for the rule. A flight's returns are 18's (b)
    bool const flees = std::any_of(in.entries, in.entries + in.entryCount,
                                   [](Entry const& entry) { return entry.kind == Kind::AwayFrom; });
    bool const rests = judged && step.plain.rests && now.decision.move == Move::Stand;
    Point3 const stood{shore.decidedAt.x, shore.decidedAt.y, shore.decidedAt.z};
    Check(4, !rests || past.swings.ToAndFro(stood), "water: a bot that did not go to and fro was stopped");
    past.swings.Note(flees ? -1 : value, DIRECTIONS_IN_SPACE, stood, rests);
    bool const refusedLast = IsWaterMove(before) && refused.Has(static_cast<std::size_t>(before));
    if (shore.still && !flees && past.swings.Add(value, refusedLast || lastForcedOff, DIRECTIONS_IN_SPACE))
        CountSwing(past.swings);
    if (shore.still && !flees && alternates)
    {
        bool const moves = IsWaterMove(before) && IsWaterMove(value);
        bool const beside = moves && !turnsFar(before);
        int kind = -1;
        if ((IsWaterMove(before) && refused.Has(static_cast<std::size_t>(before))) ||
            (IsWaterMove(value) && past.refused.Has(static_cast<std::size_t>(value))))
            kind = 0;
        else if ((IsWaterMove(before) && lastForcedOff) || past.forcedOff)
            kind = 1;
        else if (insideNow && past.inside && !past.wobbled)
            kind = 2;
        else if ((past.under[0] != past.under[1] || changes) && !past.crossed)
            kind = 3;
        else if (in.commitMs && moves && (beside || past.ended || past.endedBefore) &&
                 ++past.reasoned <= COMMIT_WOBBLES)
            kind = beside ? 4 : 5;
        past.wobbled = past.wobbled || kind == 2;
        past.crossed = past.crossed || kind == 3;
        if (kind >= 0)
            ++waterCount.returns[static_cast<std::size_t>(kind)];
        if (Traced())
            std::printf("   invariant 4: %d -> %d -> %d, %s\n", past.moves[0], before, value,
                        kind < 0 ? "FAILS" : WATER_RETURNS[static_cast<std::size_t>(kind)]);
        Check(4, kind >= 0, "water: the direction alternates in a world that stands still");
    }
    past.moves = {before, value};
    past.under = {past.under[1], now.water};
    past.closed = now.closed;
    past.refused = refused;
    past.forcedOff = lastForcedOff;
    past.inside = insideNow;
    past.endedBefore = past.ended;
    ++past.steps;
}

// Which rule decides (§3), at a ceiling of 50
void CaseWaterRule()
{
    currentCase = "water-rule";
    std::array<Unit, 2> units{Swimmer(1, {5.0f, 0.0f, 47.9f}, 0.0f), Swimmer(2, {5.0f, 0.0f, 48.1f}, 0.0f)};
    Unit late = units[0];
    late.z = 49.0f;
    auto const decides = [&](float room, std::vector<Entry> const& entries, bool before = false)
    {
        Input in;
        in.ceiling = 50.0f;
        in.bot.z = 50.0f - room;
        in.units = units.data();
        in.unitCount = units.size();
        in.chased = &late;
        in.entries = entries.data();
        in.entryCount = entries.size();
        in.memory.water = before;
        Check(0, !WaterDecides(in, false, true) && !WaterDecides(in, true, false),
              "water: the water rule decides for a bot that does not swim, or is in no box");
        return WaterDecides(in, true, true);
    };
    Entry const post = PointEntry({5.0f, 0.0f}, Kind::Within, 1.0f, Rank::TestPlace);
    Entry const home = PointEntry({-5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome);
    Check(0, !decides(1.0f, {post}) && decides(1.01f, {post}) && decides(1.01f, {home}),
          "water: under the surface is not over 1 yd of room");
    Check(0, !decides(0.5f, {post}, true) && decides(0.51f, {post}, true) && decides(0.51f, {home}, true),
          "water: a bot under the surface is not kept down to 0.5 yd of room");

    auto const at = [](float z, Span span, bool close = false, Kind kind = Kind::Within)
    {
        Entry entry = PlaceIn({5.0f, 0.0f, z}, span, kind, 1.0f, Rank::TestPlace);
        entry.close = close;
        return entry;
    };
    Entry const target = UnitEntry(1, Kind::Within, 5.0f, Rank::TestBand);
    Entry beside = target;
    beside.anchor = Anchor::Offset;
    Entry seen = target;
    seen.late = true;
    for (Entry const& below : {at(47.9f, Span::Space), at(47.9f, Span::Height), at(49.0f, Span::Space, true),
                               at(50.0f, Span::Space, true), target, beside})
        Check(0, decides(0.0f, {post, below}) && decides(-1.0f, {below}) && !decides(0.0f, {below, home}),
              "water: a wish below takes no bot down, or a flight's");
    for (Entry const& none :
         {at(48.1f, Span::Space), at(48.1f, Span::Height), at(30.0f, Span::Map), at(49.0f, Span::Map, true),
          at(30.0f, Span::Space, false, Kind::FartherThan), UnitEntry(1, Kind::FartherThan, 5.0f, Rank::TestKeepOut),
          UnitEntry(2, Kind::Within, 5.0f, Rank::TestBand), UnitEntry(3, Kind::Within, 5.0f, Rank::TestBand), seen})
        Check(0, !decides(0.0f, {none}), "water: a bot goes down for what is not below");

    // The memory the land rule is handed
    for (std::size_t n = 0; n < DIRECTIONS_IN_SPACE; ++n)
    {
        Memory memory;
        memory.lastDirection = static_cast<std::uint8_t>(n);
        memory.headedAtMs = 7;
        memory.water = true;
        memory = MemoryForLand(memory);
        Point const way = Level(DirectionIn<Point3>(n));
        bool const straight = Length(way) < 0.5f;
        Check(0,
              straight
                  ? memory.lastDirection == NO_DIRECTION
                  : memory.lastDirection < DIRECTIONS && Dot(way, Direction(memory.lastDirection)) > Length(way) - EPS,
              "water: the land rule is not handed the level direction over the same bearing");
        Check(0, !memory.water && memory.headedAtMs == 7, "water: the hand-over changes more than the direction");
    }
    Check(0, MemoryForLand({}).lastDirection == NO_DIRECTION,
          "water: the hand-over gives a bot that stood a direction");
    // ... under which a kept heading goes on: 0.4 s old, and what the bot wants is a quarter turn to the left
    for (std::uint8_t const last : {std::uint8_t{32}, std::uint8_t{41}})
    {
        Shore shore({0.0f, 0.0f, 0.0f});
        shore.in.commitMs = COMMIT_PLAY_MS;
        shore.in.memory.started = true;
        shore.in.memory.water = true;
        shore.in.memory.lastDirection = last;
        shore.in.memory.headedAtMs = shore.in.nowMs - 400;
        shore.entries = {PointEntry({0.0f, 40.0f}, Kind::Within, 1.0f, Rank::TestPlace)};
        Shore::Played const out = shore.Go();
        Check(0, !out.water && out.decision.candidate == (last == 32 ? 0 : 6),
              "water: a heading does not go on over the change of rule");
    }
}

// On the surface the land rule reads no height: neither an entry's, its span, a unit's climb nor the ceiling
void CaseWaterLand()
{
    currentCase = "water-land";
    Generator gen(SEED);
    bool same = true;
    for (int i = 0; i < 400; ++i)
    {
        std::vector<Unit> units{Swimmer(1, {gen.Range(-12.0f, 12.0f), gen.Range(-12.0f, 12.0f), 0.0f}, 6.0f)};
        units[0].moving = true;
        std::vector<Entry> entries{
            PointEntry({gen.Range(-20.0f, 20.0f), gen.Range(-20.0f, 20.0f)}, Kind::Within, 2.0f, Rank::TestPlace),
            PointEntry({gen.Range(-8.0f, 8.0f), gen.Range(-8.0f, 8.0f)}, Kind::FartherThan, 5.0f, Rank::FightDanger),
            UnitEntry(1, Kind::Within, 8.0f, Rank::TestBand)};
        entries[0].close = i % 2;
        Input in;
        in.bot.speed = SWIM_SPEED;
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.unitCount = units.size();
        in.entryCount = entries.size();
        auto const decide = [&]
        {
            in.units = units.data();
            in.entries = entries.data();
            Decision const d =
                Decide(in, [](float, float yards) { return GroundAnswer{Ground::Floor, yards, 0.0f, 0.0f, 0.0f}; })
                    .decision;
            return std::array<float, 4>{static_cast<float>(d.move), static_cast<float>(d.candidate), d.angle, d.yards};
        };
        std::array<float, 4> const flat = decide();
        in.ceiling = -3.0f;
        units[0].movePitch = 1.0f;
        for (Entry& entry : entries)
        {
            entry.z = -20.0f;
            entry.span = Span::Space;
            entry.band = 1.0f;
        }
        same = same && decide() == flat;
    }
    Check(0, same, "water: the land rule reads a height");
}

// §8's pier: 9 yd over a creature it is out of a keep-out of 8 yd in space and inside it on the map
void CaseWaterPier()
{
    currentCase = "water-pier";
    Block const pier{{0.0f, -30.0f, -0.8f}, {6.0f, 30.0f, 0.5f}};
    auto const world = [&](Point3 const& at, std::vector<Entry> const& entries)
    {
        Shore shore(at);
        shore.blocks = {pier};
        shore.piers = {pier};
        shore.units = {Swimmer(1, {3.0f, 0.0f, -9.0f}, 0.0f), Swimmer(2, {3.0f, 0.0f, -4.0f}, 0.0f)};
        shore.entries = entries;
        shore.entries.push_back(UnitEntry(1, Kind::FartherThan, 8.0f, Rank::TestKeepOut));
        return shore;
    };
    Entry const onPier = PointEntry({3.0f, 0.0f}, Kind::Within, 1.0f, Rank::TestPlace);
    for (float const z : {0.0f, -3.0f})  // without a wish below, from the surface and from below it
    {
        Shore shore = world({-7.0f, 0.0f, z}, {onPier, Air()});
        Shore::Played out;
        bool dry = false;
        for (int step = 0; step < 60; ++step)
        {
            out = shore.Go();
            dry = dry || shore.PierAt(shore.in.bot.x, shore.in.bot.y);
        }
        Check(74, shore.changes == (z < 0.0f ? 1 : 0) && !shore.returns && !dry && !out.water,
              "water: beside a pier the rules send the bot to and fro");
        float const onMap = std::hypot(shore.in.bot.x - 3.0f, shore.in.bot.y);
        Check(0, out.decision.move == Move::Stand && onMap > 7.7f && onMap < 9.0f && !shore.in.bot.z,
              "water: the surface beside a pier is not the land rule's");
    }
    // With one: in the water it stays the water rule's, off the pier it steps in once
    for (Point3 const& at : {Point3{-5.5f, 0.0f, 0.0f}, Point3{-5.5f, 0.0f, -3.0f}, Point3{3.0f, 0.0f, 0.5f}})
    {
        Shore shore = world(at, {onPier, UnitEntry(2, Kind::Within, 5.0f, Rank::TestBand)});
        Shore::Played out;
        bool dry = false;
        bool wet = false;
        for (int step = 0; step < 60; ++step)
        {
            out = shore.Go();
            bool const on = shore.PierAt(shore.in.bot.x, shore.in.bot.y) && shore.in.bot.z > 0.0f;
            wet = wet || !on;
            dry = dry || (wet && on);
        }
        Check(74, shore.changes == (at.z > 0.0f ? 1 : 0) && !shore.returns && !dry && out.water,
              "water: a wish below a pier sends the bot to and fro");
        Check(0,
              out.decision.move == Move::Stand && shore.To({3.0f, 0.0f, -4.0f}) < 6.0f &&
                  shore.To({3.0f, 0.0f, -9.0f}) > 7.7f,
              "water: a wish below a pier is not reached from the water beside it");
    }
}

void CaseWaterCorner()
{
    currentCase = "water-corner";
    // From the surface under a lip that hangs 0.5 yd deep, to a corner 1 yd deep and one behind it
    std::array<Point3, 2> const corners{Point3{9.0f, 0.0f, -1.0f}, Point3{16.0f, 0.0f, -1.0f}};
    for (bool const close : {true, false})
    {
        Shore shore({0.0f, 0.0f, 0.0f});
        shore.blocks = {{{10.0f, -30.0f, -0.5f}, {40.0f, 30.0f, 3.0f}}};
        std::size_t corner = 0;
        bool water = true;
        for (int step = 0; step < 40 && corner < corners.size(); ++step)
        {
            shore.entries = {PlaceIn(corners[corner], Span::Space, Kind::Within, 0.5f, Rank::TestPlace)};
            shore.entries[0].close = close;
            Shore::Played const out = shore.Go();
            water = water && out.water;
            corner += out.water && shore.To(corners[corner]) <= 0.5f + EPS ? 1 : 0;
        }
        Check(0, close ? water && corner == 2 && !shore.changes : !corner,
              "water: a dive's corner 1 yd deep is not swum to from the surface, or a mere place is");
    }

    // A corner that ends the stretch is the way's last, whatever the rounding
    bool last = true;
    for (int k = 1; k <= 200; ++k)
    {
        float const yards = 0.3f + 0.01f * static_cast<float>(k);
        Pool pool({0.1f * static_cast<float>(k), 0.3f, -8.0f});
        pool.entries = {PlaceIn(Add(pool.At(), Scale(Point3{0.6f, 0.0f, -0.8f}, yards)), Span::Space, Kind::Within,
                                AIR_YARDS, Rank::TestPlace)};
        pool.entries[0].close = pool.entries[0].way = true;
        last = last && pool.Step().decision.last;
    }
    Check(58, last, "water: the stretch that ends at a way's corner is not its last");

    // ... on land too
    last = true;
    for (int k = 1; k <= 200; ++k)
    {
        float const yards = 0.3f + 0.01f * static_cast<float>(k);
        World world = OpenWorld({0.1f * static_cast<float>(k), 0.3f});
        Entry corner = PointEntry(Add(Point{world.bot.x, world.bot.y}, Scale(Point{0.6f, -0.8f}, yards)), Kind::Within,
                                  AIR_YARDS, Rank::TestPlace);
        corner.close = corner.way = true;
        Input in;
        in.bot = world.bot;
        in.entries = &corner;
        in.entryCount = 1;
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.nowMs = 1000;
        Output const out =
            Decide(in, [&](float angle, float length) { return GroundOf(world, {in.bot.x, in.bot.y}, angle, length); });
        last = last && out.decision.move == Move::Go && out.decision.last;
    }
    Check(58, last, "close-way: the stretch that ends at a way's corner is not its last");
}

void CaseWaterFlight()
{
    currentCase = "water-flight";
    std::vector<Entry> const camp{PointEntry({3.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome),
                                  PointEntry({1.0f, 2.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome),
                                  PointEntry({2.0f, -2.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome)};
    // Over a camp on the bed, facing it: level away from it, for up gains nothing
    {
        Shore shore({0.0f, 0.0f, -34.0f});
        shore.entries = camp;
        bool level = true;
        for (int step = 0; step < 20; ++step)
        {
            float const homes = shore.Homes();
            Shore::Played const out = shore.Go();
            level = level && out.water && out.decision.candidate < DIRECTIONS && shore.in.bot.z == -34.0f &&
                    shore.Homes() > homes;
        }
        Check(0, level && !shore.returns, "water: a flight over a camp on the bed does not leave level");
    }
    // With its chasers behind it and air wanted, and what it fought still down there: it rises on slants that lead
    // away, from the surface on it is the land rule's, on the same bearing, and never goes down again
    {
        Shore shore({0.0f, 0.0f, -9.0f});
        shore.entries = camp;
        shore.entries.push_back(Air());
        shore.entries.push_back(UnitEntry(1, Kind::Within, 5.0f, Rank::TestBand));
        for (std::uint64_t id = 1; id <= 3; ++id)
        {
            Unit unit = Swimmer(id, {camp[id - 1].x, camp[id - 1].y, -16.0f}, 0.0f);
            unit.targetsBot = true;
            shore.units.push_back(unit);
            shore.entries.push_back(UnitEntry(id, Kind::FartherThan, 5.0f, Rank::FlightReach));
        }
        bool away = true;
        bool straight = false;
        std::uint8_t slant = NO_DIRECTION;
        std::uint8_t handed = NO_DIRECTION;
        Shore::Played out;
        for (int step = 0; step < 50; ++step)
        {
            float const homes = shore.Homes();
            std::uint8_t const last = shore.in.memory.lastDirection;
            bool const under = shore.in.memory.water;
            out = shore.Go();
            away = away && out.decision.move == Move::Go && shore.Homes() > homes;
            straight = straight || (out.water && out.decision.candidate >= STRAIGHT_UP);
            if (under && !out.water)
            {
                slant = last;
                handed = out.decision.candidate;
            }
        }
        Check(0, away && !straight && !shore.returns, "water: a flight to air does not lead away in each step");
        Check(0, shore.changes == 1 && !out.water && !shore.in.bot.z,
              "water: a flight that has come up goes down again");
        Check(0, slant >= DIRECTIONS && slant < SLANTS_DOWN && handed == 3 * (slant - DIRECTIONS),
              "water: a flight that comes up turns at the surface");
        // It is over: what lies below takes the bot down
        shore.entries = {UnitEntry(1, Kind::Within, 5.0f, Rank::TestBand)};
        for (int step = 0; step < 50; ++step)
            out = shore.Go();
        Check(0, out.water && shore.in.bot.z < -9.0f, "water: a wish below does not count after the flight");
    }
    // In a shaft 2 yd wide nothing leads away: up and out over its rim; under a lid up, and then down and out
    for (bool const lid : {false, true})
    {
        Shore shore({0.0f, 0.0f, -20.0f});
        shore.blocks = {{{-9.0f, -9.0f, -30.0f}, {-1.0f, 9.0f, -6.0f}},
                        {{1.0f, -9.0f, -30.0f}, {9.0f, 9.0f, -6.0f}},
                        {{-9.0f, -9.0f, -30.0f}, {9.0f, -1.0f, -6.0f}},
                        {{-9.0f, 1.0f, -30.0f}, {9.0f, 9.0f, -6.0f}}};
        if (lid)
            shore.blocks.push_back({{-9.0f, -9.0f, -7.0f}, {9.0f, 9.0f, -6.0f}});
        shore.entries = camp;
        bool goes = true;
        int turns = 0;
        std::uint8_t last = NO_DIRECTION;
        for (int step = 0; step < 60; ++step)
        {
            Shore::Played const out = shore.Go();
            goes = goes && out.decision.move == Move::Go;
            if (out.water && out.decision.candidate >= STRAIGHT_UP)
            {
                turns += last != NO_DIRECTION && out.decision.candidate != last ? 1 : 0;
                last = out.decision.candidate;
            }
        }
        Check(0, goes && turns == (lid ? 1 : 0), "water: a flight in a shaft stands, or turns to and fro");
        Check(0, shore.in.bot.x < -9.0f && (lid ? shore.in.bot.z < -30.0f : shore.in.bot.z > -7.5f),
              "water: a flight does not find out of a shaft");
    }
}

void CaseWaterReport()
{
    currentCase = "water-report";
    // The bot swims off 6 yd over a creature with a reach of 6: into its circle, if its band is that high
    for (float const band : {4.0f, 7.0f})
    {
        Pool pool({0.0f, 0.0f, -20.0f});
        pool.units = {Swimmer(1, {0.0f, 0.0f, -26.0f}, 6.0f, band)};
        pool.entries = {PlaceIn({20.0f, 0.0f, -20.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestHoldStill)};
        Report const report = pool.Step().report;
        Check(0, std::fabs(report.entries[0].yards - 19.0f) < EPS, "water: a place is not measured in space");
        if (band < 6.0f)
            Check(0, !report.enteredCount && report.entries[1].state == EntryState::Holds,
                  "water: a creature is entered out of its band");
        else
            Check(0,
                  report.enteredCount == 1 && report.entered[0].id == 1 &&
                      std::fabs(report.entered[0].yards - 6.0f) < EPS &&
                      report.entries[1].state == EntryState::Broken &&
                      std::fabs(report.entries[1].yards - 3.0f) < EPS && report.entries[1].closing,
                  "water: a creature is not entered inside its band, or measured on the map");
    }
    // Under a wide roof the way along it brings no air: no progress, for a level is measured by height alone
    Pool roofed({0.0f, 0.0f, -6.0f});
    roofed.blocks = {{{-200.0f, -200.0f, -5.0f}, {200.0f, 200.0f, -3.0f}}};
    roofed.entries = {Air(), PlaceIn({60.0f, 0.0f, -6.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    OutputAt<Point3> out;
    for (std::uint32_t ms = 0; ms <= NO_PROGRESS_MS; ms += STEP_MS)
    {
        Check(0, !out.report.noProgress, "water: no progress is said too soon");
        out = roofed.Swim();
    }
    Check(0, out.report.noProgress && roofed.in.bot.x > 10.0f && std::fabs(out.report.entries[0].yards - 5.9f) < EPS,
          "water: a way along a roof counts as progress to the air");
    // Straight down is progress
    Pool dive({0.0f, 0.0f, -1.5f});
    dive.entries = {PlaceIn({0.0f, 0.0f, -35.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    for (int step = 0; step < 30; ++step)
        Check(0, !dive.Swim().report.stuckMs, "water: a dive is no progress");
}

// Quick turns, the wobble and its text with the directions of water
void CaseWaterTurns()
{
    currentCase = "water-turns";
    struct Turn
    {
        std::uint8_t move;
        bool water = true;
    };
    auto const quick = [](std::array<Turn, 3> const& moves)
    {
        QuickTurns turnsOf;
        std::uint32_t ms = 0;
        for (Turn const& turn : moves)
        {
            ms += STEP_MS;
            if (turn.water)
                turnsOf.Add<Point3>(turn.move, ms);
            else
                turnsOf.Add(turn.move, ms);
        }
        return turnsOf.count;
    };
    Check(0, !quick({{{0}, {24}, {0}}}) && !quick({{{0}, {3}, {0}}}) && !quick({{{24}, {41}, {25}}}),
          "water: a correction by a neighbour is a quick turn");
    Check(0,
          quick({{{0}, {4}, {0}}}) == 1 && quick({{{0}, {40}, {1}}}) == 1 && quick({{{24}, {41}, {24}}}) == 1 &&
              quick({{{40}, {41}, {40}}}) == 1 && quick({{{24}, {32}, {24}}}) == 1,
          "water: a turn away and back is no quick turn");
    Check(0,
          quick({{{0, false}, {3, false}, {0, false}}}) == 1 && !quick({{{9}, {27}, {9, false}}}) &&
              quick({{{1}, {41}, {2, false}}}) == 1,
          "water: the quick turns of a bot that comes up are counted wrongly");

    auto const only = [](std::size_t direction)
    {
        DirectionSet set;
        set.Add(direction);
        return set;
    };
    Check(0,
          Wobbles(24, 40, 24, {}, {}) && !Wobbles(24, 40, 24, {}, only(40)) && !Wobbles(24, 40, 24, only(24), {}) &&
              !Wobbles(24, 40, 25, {}, {}),
          "water: A, B, A in space is no wobble unless the water forced it");

    // What the water and the surface refused
    Pool pool({0.0f, 0.0f, -0.05f});
    pool.blocks = {{{2.0f, -1.0f, -5.0f}, {3.0f, 1.0f, 1.0f}}};
    pool.entries = {PlaceIn({20.0f, 0.0f, 0.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace)};
    OutputAt<Point3> out = pool.Step();
    bool closed = out.refused > 0;
    std::uint32_t cut = 0;
    for (std::size_t c = 0; c < DIRECTIONS_IN_SPACE; ++c)
    {
        bool const rises = DirectionIn<Point3>(c).z > 0.0f;
        cut += out.closed.Has(c) && !rises ? 1 : 0;
        closed = closed && (!rises || out.closed.Has(c));
    }
    Check(0, closed && out.closed.Has(0) && cut == out.refused && !out.closed.Has(out.decision.candidate),
          "water: the refused directions are not named");

    pool = Pool({1.0f, 2.0f, -5.0f});
    pool.in.bot.facing = TWO_PI / 4.0f;
    pool.units = {Swimmer(7, {1.0f, 2.0f, -15.0f}, 0.0f)};
    pool.units[0].moving = true;
    pool.units[0].movePitch = TWO_PI / 8.0f;
    pool.units[0].targetsBot = true;
    pool.entries = {Air(), PlaceIn({4.0f, 6.0f, -6.0f}, Span::Space, Kind::Within, 1.0f, Rank::TestPlace),
                    PlaceIn({4.0f, 6.0f, -6.0f}, Span::Map, Kind::FartherThan, 2.0f, Rank::FightDanger),
                    UnitEntry(7, Kind::FartherThan, 5.0f, Rank::TestKeepOut)};
    std::array<float, DIRECTIONS_IN_SPACE> reached{};
    reached[3] = 1.5f;
    reached[33] = 2.0f;
    DirectionSet walls = only(3);
    walls.Add(33);
    walls.Add(STRAIGHT_UP);
    std::array<char, WOBBLE_TEXT_MAX> text{};
    WobbleCut const made =
        WobbleText(text.data(), text.size(), 25, 41, 39, pool.Step().prepared, walls, reached.data());
    std::array<char, WOBBLE_TEXT_MAX> wanted{};
    std::snprintf(wanted.data(), wanted.size(),
                  "wobble 45u down 315d f90 room5.0 w45:1.5 w45d:2.0 wup:0.0; %uo 0.0/0.0/-10.0 r5.0 v3.3/0.0/3.3 c; "
                  "%uo 3.0/4.0 r2.0; %ui -/-/5.0 r0.1; %ui 3.0/4.0/-1.0 r1.0",
                  RankOf(Rank::TestKeepOut), RankOf(Rank::FightDanger), RankOf(Rank::FightHold),
                  RankOf(Rank::TestPlace));
    Check(0, !made.cut && made.written == 4 && std::strcmp(text.data(), wanted.data()) == 0,
          "water: the wobble row does not draw the step");
    if (std::strcmp(text.data(), wanted.data()) != 0 && !tally.quiet)
        std::printf("  %s\n  %s\n", text.data(), wanted.data());
}

// What moves in a generated world, and what its sources state
struct Sea
{
    explicit Sea(std::uint32_t seed) : rng(seed), shore(Point3{}) {}

    Generator rng;
    Shore shore;
    std::vector<Entry> stated;
    List list;
    std::vector<Mover> movers;
    Unit chased;  // the first unit as the bot saw it a step ago
    int stopRenewAt = -1;
    int stunFrom = -1;
    int stunTo = -1;
    int carriedFrom = -1;
    int carriedTo = -1;
};

bool InBlock(Block const& block, Point3 const& at, float room)
{
    return at.x > block.low.x - room && at.x < block.high.x + room && at.y > block.low.y - room &&
           at.y < block.high.y + room && at.z > block.low.z - room && at.z < block.high.z + room;
}

// A solid block that does not hold the bot; false when the one drawn does
bool AddBlock(Sea& sea, Block const& block, bool pier = false)
{
    Shore& shore = sea.shore;
    if (InBlock(block, shore.At(), 0.05f))
        return false;
    shore.blocks.push_back(block);
    if (pier)
        shore.piers.push_back(block);
    return true;
}

bool MeasuresIt(Entry const& entry) { return entry.kind == Kind::Within || entry.kind == Kind::FartherThan; }

int seaCommitMs = -1;  // `swings`: every sea keeps a heading so long

void MakeSea(Sea& sea, bool flees)
{
    Generator& g = sea.rng;
    Shore& shore = sea.shore;
    Input& in = shore.in;
    shore.judged = true;
    shore.still = g.Chance(0.5f);
    shore.bed = -g.Range(6.0f, 40.0f);
    shore.rise = g.Chance(0.5f) ? 0.0f : g.Range(0.0f, 2.0f);
    in.bot.x = g.Range(-3.0f, 3.0f);
    in.bot.y = g.Range(-3.0f, 3.0f);
    in.bot.z = g.Chance(0.35f) ? shore.rise : g.Range(shore.bed + 0.1f, 0.0f);
    in.bot.facing = g.Range(0.0f, TWO_PI);
    in.bot.speed = g.Chance(0.75f) ? SWIM_SPEED : g.Range(2.5f, 9.4f);
    in.bot.petYards = g.Chance(0.15f) ? 4.0f : 0.0f;
    in.commitMs = g.Chance(0.5f) ? COMMIT_PLAY_MS : 0;
    if (seaCommitMs >= 0)
        in.commitMs = static_cast<std::uint32_t>(seaCommitMs);

    // Roofs, walls, wrecks and hills; a shaft around the bot, open or with a lid
    for (int i = g.Int(0, 5); i > 0; --i)
    {
        int const kind = g.Int(0, 3);
        Point3 const at{g.Range(-18.0f, 18.0f), g.Range(-18.0f, 18.0f), g.Range(shore.bed, -1.0f)};
        Point3 half{g.Range(3.0f, 10.0f), g.Range(3.0f, 10.0f), g.Range(0.5f, 1.5f)};
        if (kind == 1)
            (g.Chance(0.5f) ? half.x : half.y) = g.Range(0.2f, 1.0f);
        if (kind)
            half.z = g.Range(1.0f, 10.0f);
        Block block{Sub(at, half), Add(at, half)};
        block.high.z = std::min(block.high.z, -0.3f);
        if (kind == 3)
            block.low.z = shore.bed - 1.0f;
        AddBlock(sea, block);
    }
    if (g.Chance(0.15f))
    {
        float const room = g.Range(0.6f, 4.0f);
        float const top = std::min(in.bot.z + g.Range(1.0f, 10.0f), -0.5f);
        float const low = std::max(in.bot.z - g.Range(1.0f, 20.0f), shore.bed - 1.0f);
        float const x = in.bot.x;
        float const y = in.bot.y;
        float const far = room + g.Range(1.0f, 6.0f);
        AddBlock(sea, {{x - far, y - far, low}, {x - room, y + far, top}});
        AddBlock(sea, {{x + room, y - far, low}, {x + far, y + far, top}});
        AddBlock(sea, {{x - far, y - far, low}, {x + far, y - room, top}});
        AddBlock(sea, {{x - far, y + room, low}, {x + far, y + far, top}});
        if (g.Chance(0.4f))
            AddBlock(sea, {{x - far, y - far, top}, {x + far, y + far, top + 0.2f}});
        if (g.Chance(0.3f))  // no way out at all
            AddBlock(sea, {{x - far, y - far, low - 0.2f}, {x + far, y + far, low}});
    }
    // A shore with an upright side, and piers over the water; the mesh is floor on both
    if (g.Chance(0.35f))
    {
        float const side = g.Range(4.0f, 20.0f);
        Block bank{{-500.0f, -500.0f, -500.0f}, {500.0f, 500.0f, shore.rise + g.Range(0.0f, 1.0f)}};
        (g.Chance(0.5f) ? bank.low.x : bank.low.y) = side;
        AddBlock(sea, bank, true);
    }
    for (int i = g.Chance(0.25f) ? g.Int(1, 2) : 0; i > 0; --i)
    {
        Point3 const low{g.Range(-18.0f, 10.0f), g.Range(-18.0f, 10.0f), -g.Range(1.0f, 2.0f)};
        AddBlock(sea,
                 {low, {low.x + g.Range(3.0f, 14.0f), low.y + g.Range(3.0f, 14.0f), shore.rise + g.Range(0.0f, 1.0f)}},
                 true);
    }
    if (g.Chance(0.1f))
    {
        Point3 const low{g.Range(-15.0f, 10.0f), g.Range(-15.0f, 10.0f), g.Range(shore.bed, -2.0f)};
        Block const hole{low, {low.x + g.Range(2.0f, 10.0f), low.y + g.Range(2.0f, 10.0f), g.Range(low.z, 1.0f)}};
        if (!InBlock(hole, {in.bot.x, in.bot.y, std::min(in.bot.z, 0.0f)}, 0.05f))
            shore.uncovered.push_back(hole);
    }

    auto const place = [&](float spread)
    { return Point3{g.Range(-spread, spread), g.Range(-spread, spread), g.Range(shore.bed, 0.0f)}; };
    int const chasers = flees ? g.Int(1, 5) : 0;
    int const count = flees ? chasers + g.Int(0, 5) : g.Int(1, 5);
    for (int i = 0; i < count; ++i)
    {
        bool const chases = i < chasers || (!flees && !shore.still && g.Chance(0.2f));
        bool const casts = !chases && g.Chance(0.25f);
        Unit unit = Swimmer(static_cast<std::uint64_t>(i) + 1, place(i < chasers ? 10.0f : 20.0f),
                            chases || g.Chance(0.3f) ? 0.0f
                            : casts                  ? g.Range(8.0f, 18.0f)
                                                     : g.Range(3.0f, 12.0f),
                            g.Chance(0.7f) ? g.Range(3.0f, 8.0f) : NO_BAND_YARDS);
        unit.attacksFromRange = casts;
        unit.allowedSpeed = g.Chance(0.1f) ? 0.0f : g.Range(2.0f, 7.0f);
        unit.closesTo = 2.0f;
        unit.facing = g.Range(0.0f, TWO_PI);
        unit.moveAngle = unit.facing;
        unit.movePitch = g.Chance(0.5f) ? 0.0f : g.Range(-1.5f, 1.5f);
        Mover mover = Mover::Stand;
        if (chases)
        {
            unit.targetsBot = true;
            unit.state = UnitState::FightsBot;
            mover = Mover::Chaser;
        }
        else if (g.Chance(0.05f))
            unit.state = g.Chance(0.5f) ? UnitState::RunsHome : UnitState::FightsOther;
        if (!chases && g.Chance(0.6f))
            mover = g.Chance(0.15f) ? Mover::Blinker : Mover::Straight;
        if (g.Chance(0.1f))
            unit.side = Side::Ally;
        if (g.Chance(0.1f))
        {
            unit.inSight = false;
            unit.unseenSeconds = g.Range(0.0f, 2.0f);
        }
        sea.movers.push_back(shore.still ? Mover::Stand : mover);
        unit.moving = sea.movers.back() != Mover::Stand && unit.allowedSpeed > 0.0f;
        shore.units.push_back(unit);
    }

    std::vector<Entry>& stated = sea.stated;
    auto const span = [&] { return g.Chance(0.4f) ? Span::Map : Span::Space; };
    if (flees)
    {
        for (int i = 0; i < chasers; ++i)
        {
            Point3 const home = place(20.0f);
            Entry entry = PlaceIn(home, Span::Space, Kind::AwayFrom, 0.0f, Rank::FlightHome);
            if (g.Chance(0.15f))  // from a unit, last seen elsewhere
            {
                entry.anchor = Anchor::Unit;
                entry.unitId = static_cast<std::uint64_t>(i) + 1;
            }
            stated.push_back(entry);
            if (g.Chance(0.7f))
                stated.push_back(UnitEntry(static_cast<std::uint64_t>(i) + 1, Kind::FartherThan, FLEE_REACH_YARDS,
                                           Rank::FlightReach));
        }
        if (g.Chance(0.5f))
            stated.push_back(PlaceIn(place(18.0f), span(), Kind::Within, 3.0f, Rank::FlightTrail));
    }
    else
    {
        if (g.Chance(0.6f))
        {
            Entry reach = UnitEntry(1, Kind::Within, g.Range(3.0f, 12.0f), Rank::FightReach);
            reach.late = g.Chance(0.25f);
            if (g.Chance(0.2f))
            {
                reach.anchor = Anchor::Offset;
                reach.x = g.Range(-4.0f, 4.0f);
                reach.y = g.Range(-4.0f, 4.0f);
                reach.range = 2.0f;
            }
            stated.push_back(reach);
        }
        if (g.Chance(0.4f))
            stated.push_back(UnitEntry(1, Kind::FartherThan, g.Range(3.0f, 10.0f), Rank::TestKeepOut));
        if (g.Chance(0.35f))
            stated.push_back(PlaceIn(place(12.0f), span(), Kind::FartherThan, g.Range(3.0f, 6.0f), Rank::FightDanger));
        if (g.Chance(0.7f))
            stated.push_back(PlaceIn(place(20.0f), span(), Kind::Within, g.Range(0.5f, 4.0f), Rank::TestPlace));
        if (g.Chance(0.1f))
            stated.push_back(PlaceIn(place(1.0f), Span::Height, Kind::Within, g.Range(0.5f, 3.0f), Rank::StandNear));
        if (g.Chance(0.1f))
            stated.push_back(UnitEntry(static_cast<std::uint64_t>(count), Kind::DefaultRank, 0.0f, Rank::FightKeepLow));
        if (g.Chance(0.1f))
            stated.push_back(
                UnitEntry(static_cast<std::uint64_t>(g.Int(1, count)), Kind::DefaultDrop, 0.0f, Rank::Walk));
    }
    if (g.Chance(0.35f))
        stated.push_back(Air());
    if (g.Chance(0.3f))  // a corner of the way to air, or of any way
    {
        Entry corner = PlaceIn(place(15.0f), g.Chance(0.8f) ? Span::Space : Span::Map, Kind::Within, WAY_AIM_YARDS,
                               g.Chance(0.5f) ? Rank::FightHold : Rank::Walk);
        corner.close = true;
        corner.way = g.Chance(0.4f);
        stated.push_back(corner);
    }
    if (g.Chance(0.1f) && !stated.empty())  // ... of any rank
        stated[static_cast<std::size_t>(g.Int(0, static_cast<int>(stated.size()) - 1))].rank =
            static_cast<std::uint8_t>(g.Int(0, static_cast<int>(RankOf(Rank::Walk))));
    // The rule takes a close point to be alone at its rank: straight to it serves nothing else there (INTERFACE.md §4)
    auto close = std::find_if(stated.begin(), stated.end(), [](Entry const& entry) { return entry.close; });
    if (close != stated.end())
    {
        Entry corner = *close;
        stated.erase(close);
        if (corner.rank == in.defaultRank)
            ++corner.rank;
        stated.erase(std::remove_if(stated.begin(), stated.end(),
                                    [&](Entry const& entry) { return entry.rank == corner.rank && MeasuresIt(entry); }),
                     stated.end());
        stated.push_back(corner);
    }
    if (shore.still)
        return;
    if (g.Chance(0.15f))
        sea.stopRenewAt = g.Int(10, 40);
    if (g.Chance(0.1f))
    {
        sea.stunFrom = g.Int(3, 30);
        sea.stunTo = sea.stunFrom + g.Int(2, 8);
    }
    if (g.Chance(0.1f))
    {
        sea.carriedFrom = g.Int(3, 30);
        sea.carriedTo = sea.carriedFrom + g.Int(2, 5);
    }
}

void TraceSea(Sea const& sea, int step, Shore::Played const& now, Bot const& bot)
{
    Decision const& d = now.decision;
    std::printf("step %d %s bot (%.2f, %.2f, %.2f) move %d cand %d%s state %d end (%.2f, %.2f, %.2f)\n", step,
                now.water ? "water" : "land", bot.x, bot.y, bot.z, static_cast<int>(d.move), MoveValue(d),
                now.water && waterStep.straight ? " straight" : "", static_cast<int>(now.report.state), d.endX, d.endY,
                d.endZ);
    if (!now.water || !sea.shore.in.entryCount)
        return;
    std::size_t const last = sea.shore.past.steps > 1 && IsWaterMove(sea.shore.past.moves[0])
                                 ? static_cast<std::size_t>(sea.shore.past.moves[0])
                                 : STANDING;
    std::size_t const pick = waterStep.plain.decision.move == Move::Go ? waterStep.plain.decision.candidate : STANDING;
    for (std::size_t const c : {pick, last, STANDING})
    {
        std::printf("   c%zu%s%s:", c, c < STANDING && waterStep.plain.closed.Has(c) ? " closed" : "",
                    c < STANDING && waterStep.gaining.Has(c) ? " gains" : "");
        for (std::uint8_t const r : waterStep.ranks)
        {
            std::printf(" r%u=", r);
            for (std::size_t s = 0; s < (c == STANDING ? 1 : STOPS); ++s)
                std::printf("%s%.3f", s ? "/" : "", waterStep.breaks[OptionOf(c, s)][r]);
        }
        std::printf("\n");
    }
}

void PrintSea(Sea const& sea)
{
    Shore const& shore = sea.shore;
    std::printf("still %d bed %.1f mesh +%.2f commit %u speed %.2f pet %.0f\n", shore.still, shore.bed, shore.rise,
                shore.in.commitMs, shore.in.bot.speed, shore.in.bot.petYards);
    auto const print = [](char const* name, Block const& block)
    {
        std::printf("  %s (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)\n", name, block.low.x, block.low.y, block.low.z,
                    block.high.x, block.high.y, block.high.z);
    };
    for (Block const& block : shore.blocks)
        print("block", block);
    for (Block const& block : shore.uncovered)
        print("uncovered", block);
    for (std::size_t u = 0; u < shore.units.size(); ++u)
    {
        Unit const& unit = shore.units[u];
        std::printf("  unit %llu (%.1f, %.1f, %.1f) mover %d aggro %.1f band %.1f casts %d targets %d state %d\n",
                    static_cast<unsigned long long>(unit.id), unit.x, unit.y, unit.z, static_cast<int>(sea.movers[u]),
                    unit.aggroReach, std::min(unit.bandYards, 99.0f), unit.attacksFromRange, unit.targetsBot,
                    static_cast<int>(unit.state));
    }
    for (Entry const& e : sea.stated)
        std::printf(
            "  entry anchor %d unit %llu kind %d span %d (%.1f, %.1f, %.1f) range %.1f rank %u close %d way %d\n",
            static_cast<int>(e.anchor), static_cast<unsigned long long>(e.unitId), static_cast<int>(e.kind),
            static_cast<int>(e.span), e.x, e.y, e.z, e.range, e.rank, e.close, e.way);
}

// The units' next places. A chaser turns to the bot; none goes above the surface or under the bed
void MoveSea(Sea& sea)
{
    Shore& shore = sea.shore;
    for (std::size_t u = 0; u < shore.units.size(); ++u)
    {
        Unit& unit = shore.units[u];
        if (sea.movers[u] == Mover::Chaser)
        {
            Point3 const to = Sub(shore.At(), Point3{unit.x, unit.y, unit.z});
            unit.moving = unit.allowedSpeed > 0.0f && Length(to) > unit.closesTo;
            unit.moveAngle = std::atan2(to.y, to.x);
            unit.movePitch = std::atan2(to.z, Length(Level(to)));
            unit.facing = unit.moveAngle;
        }
        else if (sea.movers[u] == Mover::Blinker && sea.rng.Chance(0.1f))
            unit.x += 10.0f;
        if ((unit.z >= 0.0f && unit.movePitch > 0.0f) || (unit.z <= shore.bed && unit.movePitch < 0.0f))
            unit.movePitch = -unit.movePitch;
    }
}

void PlaySea(Sea& sea, int steps)
{
    Shore& shore = sea.shore;
    Input& in = shore.in;
    sea.chased = shore.units[0];
    if (Traced())
        PrintSea(sea);
    for (int step = 0; step < steps; ++step)
    {
        currentStep = step;
        if (step % RENEW_STEPS == 0 && (sea.stopRenewAt < 0 || step < sea.stopRenewAt))
            Replace(sea.list, SOURCE_WALK, sea.stated.data(), sea.stated.size(), in.nowMs, RENEW_LAPSE_MS);
        Lapse(sea.list, in.nowMs);
        bool ended = false;
        for (std::size_t e = 0; e < sea.list.count; ++e)
            ended = ended || Ended(sea.list.entries[e].endsAtMs, in.nowMs);
        Check(7, !ended, "water: an entry past its lapse is still in the list");
        shore.entries.assign(sea.list.entries.begin(),
                             sea.list.entries.begin() + static_cast<std::ptrdiff_t>(sea.list.count));
        in.chased = &sea.chased;
        in.bot.canMove = !(step >= sea.stunFrom && step < sea.stunTo);
        in.bot.carried = step >= sea.carriedFrom && step < sea.carriedTo;
        for (Unit& unit : shore.units)
            unit.heightToBot = std::fabs(unit.z - in.bot.z);
        Unit const seen = shore.units[0];
        Bot const bot = in.bot;
        Shore::Played const now = shore.Go();
        if (Traced())
            TraceSea(sea, step, now, bot);
        sea.chased = seen;
        for (std::size_t b = 0; now.water && b < shore.blocks.size(); ++b)
            Check(1, !InBlock(shore.blocks[b], shore.At(), -EPS), "water: the bot swam into a block");
        MoveSea(sea);
    }
    currentStep = -1;
}

// 4: a reach deep down and a place far off on the map want two headings, the deeper of them good for the first only so
// long as the bot has not just taken it. With land's hold it goes to and fro between them; without a commitment
void PlayWaterHold()
{
    currentCase = "water-hold";
    Sea sea(1);
    Shore& shore = sea.shore;
    shore.judged = true;
    shore.still = true;
    shore.bed = -29.6f;
    Input& in = shore.in;
    in.bot.x = 0.61f;
    in.bot.y = -1.21f;
    in.bot.z = 0.0f;
    in.bot.speed = 8.86f;
    shore.units = {Swimmer(1, {-6.1f, 19.2f, -24.3f}, 0.0f)};
    sea.movers = {Mover::Stand};
    sea.stated = {UnitEntry(1, Kind::Within, 5.4f, Rank::FightReach),
                  PlaceIn({15.9f, -0.9f, -22.2f}, Span::Map, Kind::Within, 3.2f, Rank::TestPlace)};
    PlaySea(sea, WATER_STEPS);
}

// Every invariant water reaches, over generated worlds. `until`: ends with the world that breaks this one
void SearchWater(int worlds, std::uint32_t first = WATER_SEED, int until = -1)
{
    for (int i = 0; i < worlds; ++i)
        for (bool const flees : {false, true})
        {
            currentSeed = first + static_cast<std::uint32_t>(i) * 7919u;
            currentCase = flees ? "water-flee-search" : "water-search";
            Sea sea(currentSeed);
            MakeSea(sea, flees);
            long const failedBefore = tally.failed;
            PlaySea(sea, WATER_STEPS);
            ++waterCount.worlds;
            waterCount.still += sea.shore.still;
            waterCount.crossed += sea.shore.still && sea.shore.past.changes;
            if (!tally.quiet && tally.failed > failedBefore && counterexamples++ < 20)
                std::printf("counterexample: %s seed %u (%ld failing checks)\n", currentCase, currentSeed,
                            tally.failed - failedBefore);
            if (until >= 0 && tally.failedBy[until])
            {
                currentSeed = 0;
                return;
            }
        }
    currentSeed = 0;
}

// 4 over runs of one heading: worlds that swung (SWING_RETURNS) under a kept heading before the bot stood for it, the
// first of 158 in 40,000 seas and 35 of 36 in 60,000 worlds on land. On land 28 of them tack past what the ground
// closes and come nearer with each turn: those go on
constexpr std::array<std::uint32_t, 60> SWINGING_SEAS{
    8508117u,   9996889u,   13243679u,  13687143u,  15809435u,  18026755u, 24781662u, 24797500u, 25153855u,
    26484247u,  28440240u,  28859947u,  31013915u,  32360145u,  33342101u, 35060524u, 37238249u, 37570847u,
    37713389u,  40619662u,  43826857u,  44903841u,  48879179u,  49750269u, 50866848u, 56315120u, 56362634u,
    56988235u,  57471294u,  58366141u,  59466882u,  60765598u,  62531535u, 62943323u, 63473896u, 68692517u,
    71606709u,  76983710u,  80673964u,  81370836u,  82954636u,  84118729u, 85013576u, 85520392u, 85916342u,
    86169750u,  89883761u,  90723175u,  92235704u,  92718763u,  93122632u, 94334239u, 96717858u, 106006845u,
    107432265u, 108572601u, 109451610u, 110425647u, 110694893u, 111059167u};
constexpr std::array<std::uint32_t, 35> SWINGING_WORLDS{
    901401664u,  918783869u,  957689916u,  988075119u,  989801461u,  1013898978u, 1019196789u, 1019941175u, 1028905483u,
    1031827594u, 1051292496u, 1055188644u, 1070630694u, 1073148936u, 1086603317u, 1091845695u, 1094767806u, 1094783644u,
    1115230502u, 1125628149u, 1132565193u, 1136009958u, 1159307656u, 1181227448u, 1184410886u, 1192892135u, 1229960974u,
    1231402232u, 1248554786u, 1259237517u, 1263632562u, 1267053570u, 1295554051u, 1344564742u, 1361107533u};

void PlaySwings()
{
    seaCommitMs = static_cast<int>(COMMIT_PLAY_MS);
    long const before = swingingWorlds;
    for (std::uint32_t const seed : SWINGING_SEAS)
    {
        currentCase = "swings";
        currentSeed = seed;
        Sea sea(seed);
        MakeSea(sea, false);
        PlaySea(sea, WATER_STEPS);
    }
    seaCommitMs = -1;
    long const seas = swingingWorlds - before;
    playCommitMs = COMMIT_PLAY_MS;
    for (std::uint32_t const seed : SWINGING_WORLDS)
    {
        currentCase = "swings";
        currentSeed = seed;
        World world(seed);
        Script script;
        MakeWorld(world, script);
        Play(world, script, WORLD_STEPS, NoStep);
    }
    playCommitMs = 0;
    currentSeed = 0;
    long const all = swingingWorlds - before;
    if (!tally.quiet)
        std::printf("worlds that swung: %ld of %zu seas and %ld of %zu worlds on land still do\n", seas,
                    SWINGING_SEAS.size(), all - seas, SWINGING_WORLDS.size());
    Check(4,
          2 * seas < static_cast<long>(SWINGING_SEAS.size()) &&
              2 * all < static_cast<long>(SWINGING_SEAS.size() + SWINGING_WORLDS.size()),
          "half of the worlds that swung or more still do");
}

void PrintWater()
{
    WaterCount const& c = waterCount;
    std::printf(
        "water search: %ld worlds (%ld stand still), %ld steps, %ld of them the water rule's, %ld straight to a point, "
        "%ld no way, %ld kept headings\n",
        c.worlds, c.still, c.steps, c.under, c.straight, c.noWay, c.committed);
    std::printf("water, worlds that stand still: %ld changed the deciding rule, once; returns by what excused them:",
                c.crossed);
    for (std::size_t k = 0; k < WATER_RETURNS.size(); ++k)
        std::printf("%s %s %ld", k ? "," : "", WATER_RETURNS[k], c.returns[k]);
    std::printf("\nwater, a flight's turns of more than 90 degrees by first cause (returns within %d steps):",
                RETURN_STEPS);
    for (std::size_t k = 0; k < TURN_CAUSES; ++k)
        std::printf("%s %s %ld (%ld)", k ? "," : "", TURN_CAUSE_NAMES[k], c.turns[k], c.turnReturns[k]);
    std::printf("\n");
}

// The wrong rules water reaches: those of the shared code, each caught by its own invariant there too, and water's own
constexpr std::array<MutantRow, 52> WATER_MUTANTS{{
    {Mutant::NoGround, "takes the best candidate without asking the ground", 1},
    {Mutant::RanksReversed, "compares the ranks in reverse", 2},
    {Mutant::RanksSummed, "sums the ranks", 2},
    {Mutant::HoldAtKeptRank, "holds the last heading at a rank the best keeps", 2},
    {Mutant::LastOverStanding, "prefers the last direction over standing", 3},
    {Mutant::TiesByOrder, "breaks ties by candidate order alone", 4},
    {Mutant::VelocityFromPlaces, "takes a velocity from two places", 5},
    {Mutant::ChaserStraight, "carries a chaser straight on", 6},
    {Mutant::NoLapse, "keeps a list without the lapse", 7},
    {Mutant::NoClock, "reports without the clock", 8},
    {Mutant::LastWorld, "reports from the previous step's world", 9},
    {Mutant::GroundPerCandidate, "tests the ground for every candidate", 10},
    {Mutant::ReadsTime, "reads the time", 11},
    {Mutant::StandingWinsTie, "lets standing win a fleeing bot's tie", 13},
    {Mutant::KeepOutAheadWithMargin, "measures a fleeing bot's keep-outs 3 s ahead with the margin", 14},
    {Mutant::AwayAboveKeepOuts, "ranks the way away above the keep-outs", 14},
    {Mutant::FleeIntoWall, "takes a heading into a wall for a fleeing bot's way out", 16},
    {Mutant::FleesFromOldPlace, "flees from where a unit was", 18},
    {Mutant::TrailBehind, "lets the trail draw a fleeing bot towards a point behind it", 18},
    {Mutant::JumpStopped, "decides in the air as on the ground", 39},
    {Mutant::BusyKeepsHome, "keeps a disc at the home of a creature that runs home or fights another", 46},
    {Mutant::NoCloseWay, "rests short of a close point", 58},
    {Mutant::CloseWayFirst, "walks to a close point whatever a higher rank wants", 58},
    {Mutant::WaitsForAnyChaser, "waits for an enemy that targets the bot and does not come", 60},
    {Mutant::WayKeepOutsWhole, "judges a keep-out over the whole look-ahead with a way under the move", 62},
    {Mutant::WayMoveWhole, "steps past the way's point", 64},
    {Mutant::CommitNoEnd, "keeps a heading for ever", 65},
    {Mutant::CommitIntoWall, "keeps a heading towards a wall", 65},
    {Mutant::CommitIntoDanger, "keeps a heading into harmful ground", 65},
    {Mutant::CommitIntoFresh, "keeps a heading into a fresh creature's circle", 65},
    {Mutant::CommitOverStanding, "keeps a heading over standing", 65},
    {Mutant::CommitInFlight, "keeps a fleeing bot's heading", 65},
    {Mutant::EveryEntryLate, "takes the chased unit late for a keep-out too", 66},
    {Mutant::WaterUnclamped, "tests the line cut at the ceiling and orders the uncut one", 1},
    {Mutant::WaterBandHere, "takes the band by the bot's height now", 2},
    {Mutant::WaterWishFlickers, "keeps the surface for the water rule after a dive, without a wish", 74},
    {Mutant::WaterPitchLost, "adds a unit's climb to its full level speed", 5},
    {Mutant::WaterChaserLevel, "closes a chaser at its own height", 6},
    {Mutant::WaterReportFlat, "reports a depth on the map", 9},
    {Mutant::WaterFilterInSpace, "counts height as a way from the homes", 17},
    {Mutant::WaterLevelNeutral, "lets a flight ignore a level", 18},
    {Mutant::WaterOnLand, "offers the slants on land", 19},
    {Mutant::WaterCommitLand, "holds back a turn of more than 30 degrees", 65},
    {Mutant::WaterFlat, "measures on the map", 72},
    {Mutant::WaterThroughSurface, "lets the forecast go on over the surface", 72},
    {Mutant::WaterHoldsUp, "offers the directions that rise at the surface", 73},
    {Mutant::WaterLastKept, "hands the land rule a slant as the last direction", 74},
    {Mutant::WaterHoldLand, "holds the last heading no longer than on land", 4},
    {Mutant::WaterBandEntry, "does not count where the bot comes into a creature's band", 72},
    {Mutant::SwingsOn, "lets a bot go to and fro", 4},
    {Mutant::SwingRestsAtOnce, "stops a bot at its first way back", 4},
    {Mutant::SwingRestsInKeepOut, "stops a bot deeper in a keep-out than its best way", 2},
}};

void WaterMutants()
{
    for (MutantRow const& row : WATER_MUTANTS)
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        mutant = row.mutant;
        PlayWaterHold();
        if (row.mutant >= Mutant::SwingsOn)
            PlaySwings();
        if (!tally.failedBy[row.invariant])
            SearchWater(WATER_MUTANT_WORLDS, WATER_SEED, row.invariant);
        mutant = Mutant::None;
        Tally const found = tally;
        tally = kept;
        currentCase = "mutants";
        bool const caught = found.failedBy[row.invariant] > 0;
        std::printf("water mutant \"%s\": %s by invariant %d (failing invariants:", row.rule,
                    caught ? "caught" : "NOT caught", row.invariant);
        for (int i = 0; i <= INVARIANTS; ++i)
            if (found.failedBy[i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught in water");
    }
}

// Timing's counts in water: 32 units at all heights, the list full
void WaterTiming()
{
    constexpr std::array<char const*, 3> passes{"open water", "every direction refused", "fleeing, open water"};
    for (std::size_t pass = 0; pass < passes.size(); ++pass)
    {
        Pool pool({0.0f, 0.0f, -20.0f});
        pool.entries = {PlaceIn({40.0f, 5.0f, -30.0f}, Span::Space, Kind::Within, 1.5f, Rank::TestPlace)};
        for (std::size_t i = 0; i < UNITS_MAX; ++i)
        {
            float const angle = static_cast<float>(i) * 0.7f;
            float const distance = 12.0f + static_cast<float>(i % 7) * 4.0f;
            Unit unit = Swimmer(
                100 + i,
                {std::cos(angle) * distance, std::sin(angle) * distance, -30.0f + static_cast<float>(i % 5) * 5.0f},
                8.0f, 6.0f);
            unit.moving = i % 2 == 0;
            unit.moveAngle = angle + 2.0f;
            unit.movePitch = 0.3f;
            unit.targetsBot = i % 8 == 0;
            pool.units.push_back(unit);
            if (pool.entries.size() < LIST_MAX - 3)
                pool.entries.push_back(
                    UnitEntry(100 + i, Kind::FartherThan, 6.0f, i % 3 == 0 ? Rank::TestKeepOut : Rank::TestBand));
        }
        pool.entries.push_back(UnitEntry(101, Kind::Within, 25.0f, Rank::TestBand));
        pool.entries.push_back(UnitEntry(101, Kind::FartherThan, 8.0f, Rank::TestBand));
        if (pass == 2)
        {
            pool.entries.resize(LIST_MAX - 5);
            for (int home = 0; home < 5; ++home)
                pool.entries.push_back(
                    PointEntry({-10.0f + static_cast<float>(home), -8.0f + 4.0f * static_cast<float>(home)},
                               Kind::AwayFrom, 0.0f, Rank::FlightHome));
        }
        pool.in.units = pool.units.data();
        pool.in.unitCount = pool.units.size();
        pool.in.entries = pool.entries.data();
        pool.in.entryCount = pool.entries.size();
        // As cheap an answer as land's: the time is the rule's
        auto const water = [&](Point3 const& from, Point3 const& to)
        { return GroundAnswer{Ground::Floor, pass == 1 ? 0.0f : Length(Sub(to, from)), to.x, to.y, to.z}; };
        constexpr int calls = 2000;
        Memory memory;
        OutputAt<Point3> last;
        float sink = 0.0f;
        auto const start = std::chrono::steady_clock::now();
        for (int i = 0; i < calls; ++i)
        {
            pool.in.memory = memory;
            pool.in.nowMs = 1000 + static_cast<std::uint32_t>(i);
            last = Decide(pool.in, water);
            memory = last.memory;
            sink += last.decision.endX;
        }
        double const us =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
        std::printf(
            "time per decision in water at the largest counts (%zu units, %zu entries, %s): %.1f us, %u water tests, "
            "%u rank breaks a step%s\n",
            last.prepared.unitCount, last.prepared.entryCount, passes[pass], us, last.groundTests, last.measured,
            sink == 12345.0f ? "." : "");
    }
}

void WaterCases()
{
    CaseWaterDirections();
    CaseWaterDive();
    CaseWaterRise();
    CaseWaterBand();
    CaseWaterAir();
    CaseWaterBetween();
    CaseWaterUnits();
    CaseWaterCommitment();
    CaseWaterRule();
    CaseWaterLand();
    CaseWaterPier();
    CaseWaterCorner();
    CaseWaterFlight();
    CaseWaterReport();
    CaseWaterTurns();
}

int main(int argc, char** argv)
{
    if (argc == 4 && std::strncmp(argv[1], "corridor", 8) == 0)
        return Corridors(argv);
    if (argc == 2 && std::strcmp(argv[1], "jumps") == 0)
    {
        JumpCases();
        std::printf("jump cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
        SearchJumps(JUMP_WORLDS, JumpKind::Fight, true);
        SearchJumps(JUMP_FLEE_WORLDS, JumpKind::Flight, true);
        SearchJumps(JUMP_HOP_WORLDS, JumpKind::Hops, true);
        std::printf("jumps: %ld passed, %ld failed\n", tally.passed, tally.failed);
        return tally.failed ? 1 : 0;
    }
    if (argc == 4 && std::strcmp(argv[1], "jumps") == 0)  // `jumps <first> <count>`: the searches from another seed
    {
        std::uint32_t const first = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
        for (JumpKind const kind : {JumpKind::Fight, JumpKind::Flight, JumpKind::Hops})
            SearchJumps(std::atoi(argv[3]), kind, true, first);
        for (int k = 0; k <= INVARIANTS; ++k)
            if (tally.failedBy[k])
                std::printf("invariant %d: %ld failed\n", k, tally.failedBy[k]);
        return tally.failed ? 1 : 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "jump-mutants") == 0)
    {
        Mutants(true);
        return tally.failed ? 1 : 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "water") == 0)
    {
        WaterCases();
        PlayWaterHold();
        PlaySwings();
        std::printf("water cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
        SearchWater(WATER_WORLDS);
        PrintWater();
        std::printf("water: %ld passed, %ld failed\n", tally.passed, tally.failed);
        return tally.failed ? 1 : 0;
    }
    if (argc == 4 && std::strcmp(argv[1], "water") == 0)  // `water <first> <count>`: the search from another seed
    {
        SearchWater(std::atoi(argv[3]), static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)));
        PrintWater();
        for (int k = 0; k <= INVARIANTS; ++k)
            if (tally.failedBy[k])
                std::printf("invariant %d: %ld failed\n", k, tally.failedBy[k]);
        return tally.failed ? 1 : 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "water-mutants") == 0)
    {
        WaterMutants();
        return tally.failed ? 1 : 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "timing") == 0)
    {
        Timing();
        WaterTiming();
        return 0;
    }
    // `swings <land|water> <first> <count> <commit ms>`: the worlds that swing, and what else fails in them
    if (argc == 6 && std::strcmp(argv[1], "swings") == 0)
    {
        std::uint32_t const first = static_cast<std::uint32_t>(std::strtoul(argv[3], nullptr, 10));
        int const worlds = std::atoi(argv[4]);
        seaCommitMs = std::atoi(argv[5]);
        printSwings = true;
        if (std::strcmp(argv[2], "water") == 0)
            SearchWater(worlds, first);
        else
        {
            playCommitMs = static_cast<std::uint32_t>(seaCommitMs);
            playSeed = first;
            Search(worlds, false);
        }
        std::printf("swings: %ld of %d worlds from %u in %s, commit %d ms\n", swingingWorlds, worlds, first, argv[2],
                    seaCommitMs);
        for (int k = 0; k <= INVARIANTS; ++k)
            if (tally.failedBy[k])
                std::printf("invariant %d: %ld failed\n", k, tally.failedBy[k]);
        return tally.failed ? 1 : 0;
    }
    if (argc >= 4 && std::strcmp(argv[1], "seeds") == 0)
        return Seeds(static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)), std::atoi(argv[3]),
                     argc > 4 ? static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 10)) : 0);
    if ((argc == 3 || argc == 4) && std::strcmp(argv[1], "trace") == 0)
    {
        bool const flee = argv[2][0] == 'f';  // `trace f<seed>`: a fleeing world
        // `trace y<seed>`: a world with a way (a case's name may begin with a w); then the commitment's ms
        bool const way = argv[2][0] == 'y';
        playCommitMs = argc == 4 ? static_cast<std::uint32_t>(std::strtoul(argv[3], nullptr, 10)) : 0;
        traceSeed = static_cast<std::uint32_t>(std::strtoul(argv[2] + (flee || way ? 1 : 0), nullptr, 10));
        traceCase = traceSeed ? nullptr : argv[2];
        tally.quiet = true;
        // `trace jump:<seed>`, `jump-flee:<seed>` or `jump-hop:<seed>`: one world of the jump searches
        if (char const* const at = std::strchr(argv[2], ':'))
        {
            traceCase = nullptr;
            tally.quiet = false;
            if (std::strncmp(argv[2], "water", 5) == 0)
            {
                traceSeed = currentSeed = static_cast<std::uint32_t>(std::strtoul(at + 1, nullptr, 10));
                Sea sea(traceSeed);
                MakeSea(sea, std::strncmp(argv[2], "water-flee", 10) == 0);
                PlaySea(sea, WATER_STEPS);
                return 0;
            }
            TraceJump(std::strncmp(argv[2], "jump-flee", 9) == 0  ? JumpKind::Flight
                      : std::strncmp(argv[2], "jump-hop", 8) == 0 ? JumpKind::Hops
                                                                  : JumpKind::Fight,
                      static_cast<std::uint32_t>(std::strtoul(at + 1, nullptr, 10)));
        }
        else if (traceCase && std::strncmp(traceCase, "jump-", 5) == 0)
            JumpCases();
        else if (traceCase)
            HandMade();
        else
        {
            currentSeed = traceSeed;
            currentCase = flee ? "flee-search" : way ? "way-search" : "search";
            World world(traceSeed);
            Script script;
            if (flee)
                MakeFleeWorld(world, script);
            else if (way)
                MakeWayWorld(world, script);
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
    fingerprintingRest = true;
    HandMade();
    TestRefusedRows();
    std::printf("hand-made cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
    Search(SEARCH_WORLDS, true);
    fingerprinting = false;
    CaseWay();
    SearchWay(WAY_WORLDS);
    CaseCommitment();
    SearchCommit(SEARCH_WORLDS);
    std::printf("commitment: alternations in worlds that stand still: %ld beside the heading, %ld after it ended\n",
                committedWobbles[0], committedWobbles[1]);
    std::printf("non-fleeing decisions: fingerprint %016llx, before AS27a %016llx\n",
                static_cast<unsigned long long>(fingerprint), static_cast<unsigned long long>(NON_FLEEING_FINGERPRINT));
    currentCase = "fingerprint";
    Check(19, fingerprint == NON_FLEEING_FINGERPRINT, "a bot that does not flee got other decisions than before AS27a");
    SearchFlee(FLEE_WORLDS, true);
    fingerprintingRest = false;
    std::printf("fleeing decisions: fingerprint %016llx, before the jumps %016llx\n",
                static_cast<unsigned long long>(fleeingFingerprint),
                static_cast<unsigned long long>(FLEEING_FINGERPRINT));
    std::printf("decisions with a way or a kept heading: fingerprint %016llx, before the jumps %016llx\n",
                static_cast<unsigned long long>(headingFingerprint),
                static_cast<unsigned long long>(HEADING_FINGERPRINT));
    std::printf("old worlds with jumps on offer: %ld directions asked, none landed\n", arcsOffered);
    Check(0, arcsOffered > 0, "no arc was asked in the old worlds");
    currentCase = "fingerprint";
    Check(19, fleeingFingerprint == FLEEING_FINGERPRINT, "a fleeing bot got other decisions than before the jumps");
    Check(19, headingFingerprint == HEADING_FINGERPRINT,
          "a bot with a way or a kept heading got other decisions than before the jumps");
    JumpCases();
    SearchJumps(JUMP_WORLDS, JumpKind::Fight, true);
    SearchJumps(JUMP_FLEE_WORLDS, JumpKind::Flight, true);
    SearchJumps(JUMP_HOP_WORLDS, JumpKind::Hops, true);
    WaterCases();
    PlayWaterHold();
    PlaySwings();
    bool constexpr room = CANDIDATES_MAX > DIRECTIONS_IN_SPACE;  // steering-room-selftest.cpp
    SearchWater(room ? WATER_ROOM_WORLDS : WATER_WORLDS);
    PrintWater();
    if constexpr (room)  // the rest asks nothing of the room
    {
        std::printf("counterexamples: %d\n", counterexamples);
        std::printf("steering-rules: %ld passed, %ld failed\n", tally.passed, tally.failed);
        return tally.failed ? 1 : 0;
    }
    SearchWatch(WATCH_WORLDS, true);
    SearchWalk(WALK_WORLDS, true);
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
        if (!*OWN_CASE[i])
            continue;
        std::printf("invariant %d: %ld checks passed, %ld failed; its case \"%s\": %ld passed\n", i, tally.passedBy[i],
                    tally.failedBy[i], OWN_CASE[i], tally.passedInOwnCase[i]);
        currentCase = "invariants";
        Check(0, tally.passedInOwnCase[i] > 0, "an invariant has no passing case of its own");
    }
    Mutants();
    WaterMutants();
    Timing();
    WaterTiming();
    std::printf("counterexamples: %d\n", counterexamples);
    std::printf("steering-rules: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
