/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTPLACERULES_H
#define _PLAYERBOT_FIGHTPLACERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "SteeringRanks.h"
#include "SteeringRules.h"

// Where a bot stands in a fight (combat foundation, PHASES-D-E.md §1, FP1 to FP6; step CF13b): the facts of one step
// in, the steering layer's ranked entries out, or no order and why. A pure function of the facts, a small memory and
// the time (FP1): nothing is stated, renewed or cleared by an action. Game-free, std only, fixed arrays, no allocation;
// the layer's own step calls it at 5 Hz and puts the entries under its source (CF13c). Proven offline by
// tests/fight-place-selftest.cpp against I-FP1 to I-FP13.
//
// Choices the design leaves open, stated for the review:
// - The reach region is the disc of the role's reach around the reach's anchor. "Covers the reach region" is decided
//   on REACH_SAMPLES points of it: its centre and three rings, the outer one at OUTER_RING of the reach. A sample
//   outside every keep-out above the reach is a free part. A sample is a real point, so a free one is never wrong; a
//   gap narrower than the rings' spacing is missed, which can only lift one keep-out more than needed, never leave the
//   region closed. Whether the bot can walk to the free part is the path's (FP4), not this rule's.
// - Decide measures a keep-out on the whole 3 s move, whatever the stop, so a free part with keep-outs behind it is
//   one the layer would never walk into, and the bot would stand short of it. FightKeepLow therefore asks for a way
//   Decide can take: standing in reach, or one of its directions whose horizon line comes nearer the target and meets
//   no area that keeps the bot out. It lifts the fewest nearest keep-outs that free both a sample and such a way, and
//   no more while one is free, so a bot goes round as far as it can and lifts more at the mouth of a pocket. A
//   keep-out the bot already stands in counts on every way: lifting it keeps the reach rather than dodging a creature
//   that came that close. Cost: (directions + samples) times (units + areas) distances, linear in each.
//   The areas' cover stays the samples' (the design's words); an approach every line of which meets an area while
//   the samples stay free is not lifted by this rule (no keep-out to lift).
// - FightKeepLow's "nearest" is measured from the bot, as a keep-out's edge (the distance to its centre less its
//   radius): the bot comes from its side, so the creature it would pass first is lifted first. Of the keep-outs that
//   cover a sample, the shortest nearest-first run that frees one sample is lifted.
// - A failed try of FightPlace: while the bot is not in its place, the place's direction from the target turns more
//   than PLACE_TURN_RADIANS from where it was when the try began (the target turned, or the group moved round it).
//   Being in the place ends the tries; PLACE_TRIES failed tries end the row for PLACE_REST_MS; a new target starts
//   afresh. The place is the disc of a quarter of the reach whose centre lies three quarters of the reach out on the
//   place's side, so a bot in it is in reach, on that side, and at least half the reach from the target's centre (a
//   disc that touched the centre let a bot coming from the front stop inside the target, in place whatever its facing).
// - CF.114: a point move of other code that has the bot (FP3) ends the place row and its tries (Result::placeYields);
//   the caller clears the row's bit, and the action's own condition switches it on again. A chase, a follow, a stop
//   or another source does not end it.
// - "Next to" a harmful area: its keep-out's edge within the bot's walk over the steering horizon, so no area a move
//   could enter within the horizon is left out; of these the DANGER_ROWS_MAX nearest.
// - CF.107 (the design named only the melee bot): one rule for every role. Where the areas near the bot cover the
//   whole reach region, the bot stays in reach while it would live LIVE_SECONDS there (its health over the least area
//   damage per second of any part of the region); the areas' rows then go to FightKeepLow, below the reach, so it
//   stands in the least of them. Else they stay at FightDanger and it steps out. AZ9: an area can be the circle round
//   an enemy (EnemyHarmStepRules.h); the margin of a near death's counts as its circle, so no bot waits there.
// - FightBack "gains" while the enemy is after another unit; (AU60a) while it casts, since a caster that casts stands
//   (F7; it may close in again between casts, F8), or while a row of the bot's table needs a distance it does not have
//   (the executor refused it for the spell's least range just now): then the row keeps the enemy's reach and
//   BACK_MARGIN_YARDS. From an enemy after the bot that is held or slower than it, the bot steps so far that its next
//   cast ends before the enemy is back, when that pays (AU60c, BackYards), and from a player in a hard fight as far as
//   a step can open (VP4); between two such steps being slower is no gain. An enemy after the bot as fast as it, not
//   casting, no row needing distance: no gain, no row.
// - VP2: a path (FP4) does not switch FightDanger off. A bot in a harmful area leaves it first (its entries: the danger
//   rows, the cast's hold and the drops, no reach, place or back), then the path is the answer again. A path whose next
//   WAY_SECONDS come into an area is broken off at the edge, and the bot stands there until its way is free. One bound
//   for both, EDGE_WAIT_MS: after it the bot crosses once, and heeds the areas no more until it is out of them (or the
//   time a crossing takes is over). While it crosses, out of reach of a target it sees again, the rows sit below the
//   reach: it does not turn back halfway.
// - FP2's permissions are this step's facts: a row is on while its permission is; the engine pass that keeps a
//   permission on until the target changes or the fight ends is the caller's (CF13c).
// - The entries are the rows first, then one per unit (a drop for a creature in the fight, a re-rank for a lifted
//   keep-out), nearest first. What finds no room is counted in `lost`, the farthest first; I-FP2 holds only when
//   nothing is lost (a near picture of UNITS_MAX creatures, all in the fight, can overflow LIST_MAX).
//
// Between casts (AU12b, awareness-4 INTERFACE.md §1): a step the layer wants between two casts goes before the next
// cast. The end of the bot's own cast makes the step due (CastEnded), and a cast refused for a step only such a gap can
// serve leaves no hold (StepGoesFirst), for STEP_FIRST_MS from the first cast refused.
namespace FightPlaceRules
{
using Steering::Rank;
using SteeringRules::Anchor;
using SteeringRules::Entry;
using SteeringRules::Kind;
using SteeringRules::Point;
using SteeringRules::Unit;

// Tuning values (FP3 to FP5)
constexpr std::size_t AREAS_MAX = 8;             // the areas read of those handed in
constexpr std::size_t DANGER_ROWS_MAX = 3;       // FP5: the nearest harmful areas
constexpr float DANGER_MARGIN_YARDS = 1.5f;      // FP5: farther than an area's radius plus this from its centre
constexpr float LIVE_SECONDS = 10.0f;            // FP5, CF.107: inside a region the areas cover, stay while living this
constexpr std::uint32_t REFUSED_HOLD_MS = 500;   // FP5: the hold after a row refused only because the bot moved
constexpr std::uint32_t STEP_FIRST_MS = 3000;    // AU12b: this long casts wait for a step between two of them
constexpr std::uint32_t ENDLESS_MOVE_MS = 5000;  // FP3: a foreign follow or chase that never ends has the bot this long
constexpr std::uint32_t FOREIGN_STOP_MS = 1000;  // FP3: a foreign stop has it this long
constexpr float FAR_YARDS = 40.0f;               // FP4: beyond this the approach is a path
constexpr float PLACE_TURN_RADIANS = 1.5707963f;  // a try fails when the place turns more than this under it
constexpr std::uint8_t PLACE_TRIES = 2;           // FP5: failed tries that end the place row ...
constexpr std::uint32_t PLACE_REST_MS = 10000;    // ... for this long
constexpr float PLACE_SLACK_YARDS = 0.25f;        // a bot this near its place's disc is in it
constexpr float PLACE_CENTRE_SHARE = 0.75f;       // the place's disc: its centre this share of the reach out ...
constexpr float PLACE_RADIUS_SHARE = 0.25f;       // ... and its radius this share
constexpr float BACK_MARGIN_YARDS = 1.0f;         // FightBack: this much beyond the enemy's reach
constexpr float BACK_STEP_YARDS = 15.0f;          // AU60c: a step from a slower enemy opens at most this much ...
constexpr std::uint32_t SLOW_FLIGHT_MS = 2000;    // AX20: a slow that has not landed by then missed
constexpr std::uint32_t BACK_BLIND_MS = 10000;    // VP14a: ... and once it cost the target's sight, rests this long
// ... for the sight is up to SIGHT_RECHECK_MS old, so the loss shows a few steps after the one that led out of it
constexpr std::uint32_t BACK_SIGHT_MS = SteeringRules::SIGHT_RECHECK_MS + 300;
constexpr float CHASER_YARDS = 25.0f;         // VP4: an attacker farther than this is not named: beyond any step's end
constexpr double HARD_FIGHT_SHARE = 0.5;      // AU.22: a fight the bot expects to end below this health is hard
constexpr float CAST_SECONDS = 1.5f;          // AU60c: the bot's next cast until one was seen (the global cooldown)
constexpr std::uint32_t TOO_CLOSE_MS = 1000;  // AU60a: an interrupt refused for its least range needs distance
constexpr float HELD_YARDS = 12.0f;           // VW.22: a step from a held enemy player begins within this
constexpr float OUTER_RING = 0.95f;           // the outer samples of the reach region, inside its edge
constexpr std::array<std::size_t, 3> RING_SAMPLES{6, 12, 18};
constexpr std::size_t REACH_SAMPLES = 1 + 6 + 12 + 18;
constexpr float GLOBAL_SECONDS = 1.5f;          // the longest global cooldown: a step goes on so much longer at most
constexpr std::uint32_t KITE_WATCH_MS = 10000;  // AU60d: a step's outcome is watched this long after it began
constexpr std::uint32_t NEVER_MS = std::numeric_limits<std::uint32_t>::max();  // a "since" of what never happened
constexpr float NO_END_SECONDS = 1.0e6f;    // AU60c: what remains of a slow without end
constexpr float RUN_SPEED = 7.0f;           // yd/s
constexpr std::size_t RING_POINTS = 8;      // AX16: the points round an enemy that a way out of its reach is sought to
constexpr float RING_YARDS = 2.0f;          // ... this far beyond that reach
constexpr std::uint32_t ROW_WAY_MS = 3000;  // ... sought at most this often
constexpr float PI = 3.14159265f;

// VP2: harmful areas on a path. The wait: players' ground spells mostly last 8 s, so most are over by then; what lasts
// longer may lie there for good, and the fight does not wait for it
constexpr std::uint32_t EDGE_WAIT_MS = 8000;
constexpr std::uint32_t CROSS_SLACK_MS = 1000;  // a crossing takes this and the straight way through at most
constexpr float WAY_SECONDS = 0.5f;             // a path is looked at this far ahead: two steps and some room
constexpr std::size_t WAY_MAX = 4;              // ... in at most so many points, the bot's own first
constexpr float WAY_SLACK_YARDS = 0.25f;        // ... and may cut a keep-out's edge by this
constexpr float WAY_MOVED_YARDS = 5.0f;         // a target gone so far has another path: it is asked anew

#ifdef FIGHT_PLACE_RULES_MUTANTS
constexpr float FIXED_STEP_YARDS = 5.0f;  // the mutant's step out of an area, whatever its size

// The selftest's wrong rules (the design's table, one per invariant I-FP1 to I-FP6), switched at run time; none of it
// exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    RefusesForeign,          // I-FP1: gives its entries while a movement that is not the layer's has the bot
    KeepOutsAlone,           // I-FP2: lifts a keep-out only when it alone closes the reach region
    HoldBelowReach,          // I-FP3: the cast's hold ranked below the reach
    RowOutlivesTarget,       // I-FP4: the reach row stays on the first target
    ReachOutOnly,            // I-FP5: the reach row only while out of reach
    FixedStep,               // I-FP6: a fixed 5 yd step out of an area
    LatchOutlivesTarget,     // I-FP4: a new selection keeps the rows an action switched on (place, back)
    PlaceTouchesTarget,      // FP5: the place's disc reaches the target's centre (CF13b's half-reach disc)
    PlaceOutlivesForeign,    // CF.114: the place row survives a point move of other code
    AreasFirstOnly,          // I-FP6 (FightAreaRules, CF.116): the merge keeps only the first hit
    GateIgnoresAreas,        // CF.116: Fight's gate ignores the areas the facts hold
    SearchEndsWithHarm,      // CF.116: a search is due only while harmed, not while the last one found an area
    UnknownDpsZero,          // CF.116: an unknown damage per second is read as 0
    ExtraReachOutlivesNode,  // CF.120: an extra role's reach outlives the node that granted it
    WalkFirstOff,            // CF.122: a walk to a melee reach never refuses the casts a move breaks
    WalkFirstAnyReach,       // CF.122: ... a walk to any reach does, a spell's or a heal's too
    WalkFirstForever,        // CF.122: ... and the walk that gains nothing never gives them back
    WalkClockUnderHold,      // CF.122: the walk's clock runs while a cast holds the bot
    ReachTakesOtherKind,     // I-FP7 (AU13): a reach grant takes the latch from another kind's reach and anchor
    BackIgnoresCast,         // I-FP8 (AU60a): FightBack does not count an enemy that casts
    BackIgnoresDistance,     // I-FP8 (AU60a): ... nor a row that needs distance
    BackWithoutGain,         // I-FP8 (AU60a): FightBack from an enemy it gains nothing on
    RefusalAlwaysHolds,      // I-FP9 (AU12b): a refused cast holds the bot whatever the step was for
    StepFirstForever,        // I-FP9 (AU12b): ... or never does, however long the casts wait
    StepFirstAnyRow,         // I-FP9 (AU12b): a step for any row leaves no hold
    DangerStepStops,         // I-FP9 (BA6): a step out of a danger is not one of them, so an attack's begin stops it
    StepEndRestarts,         // I-FP9 (AU12b): the casts' clock starts anew with each step
    CastEndNotDue,           // AU12b: the step after a cast waits for the 200 ms clock
    BackTrustsRoot,          // I-FP10 (AU60c): a root that can break counts as holding during the cast
    BackWalksAlone,          // I-FP10: the walk's time as if the slowed enemy did not follow
    BackIgnoresPays,         // I-FP10: a step from a moving enemy that costs more time than it wins
    BackIgnoresHard,         // I-FP10: ... and none in a hard fight
    BackHardSkipsLimits,     // I-FP10: a hard fight skips the limits too
    BackLongFromCreatures,   // I-FP10 (VP4): the longest step also from a creature, whoever tanks it
    BackEndsInReach,         // I-FP10 (VP4): the longest step though it ends in the enemy's reach
    BackIgnoresStep,         // I-FP10: no limit to the yards a step opens
    BackIgnoresReach,        // I-FP10: ... to the bot's own reach
    BackIgnoresWait,         // I-FP10: ... to the time the casts wait
    BackIgnoresSlowEnd,      // I-FP10: a slow that ends before the cast does
    BackSlowNeverLands,      // I-FP10 (AX20): a slow in flight counts for good
    BackShortensMoving,      // I-FP10: a shorter step from an enemy that follows
    BackOutlivesArrival,     // I-FP10: the row stays on once the step arrived
    BackStandsInGlobal,      // I-FP10: a step ends though the global cooldown lets no cast begin yet
    BackGlobalForever,       // I-FP10: ... or goes on as long as instants keep it running
    BackGlobalSkipsLimits,   // I-FP10: ... out of the bot's own reach too
    BackJudgesAgain,         // I-FP10: a step under way is judged anew
    BackNoPause,             // I-FP10: the next step does not wait for a cast
    BackTurnsWithPath,       // I-FP8 (VP14a): the row and the path to the target's sight take turns
    PathBeforeDanger,        // I-FP11 (VP2): a path is the answer before the danger rows are asked
    PathNeverWaits,          // I-FP11: a path goes into an area without a wait
    PathWaitsForever,        // I-FP11: ... or waits as long as the area lasts
    CrossingTurnsBack,       // I-FP11: a crossing heeds the area it is in
    BackTargetOnly,          // I-FP12 (VP4): a ranged bot keeps out of its target's reach only
    BackFromAnybodys,        // I-FP12: ... or out of an enemy's that a tank or a pet holds
    BackFromCasters,         // I-FP12: ... or out of a caster's
    LeapsAnywhere,           // I-FP12: a leap away from the target is taken whoever stands in the bot's reach
    HardOnlyJudged,          // I-FP13 (VP4): a fight with an enemy player is hard only by a forecast
    HardByUnseen,            // I-FP13: a player the bot does not perceive makes it hard
    PlaceForgetsHealer,      // VP16: the place behind the target is taken whether the healer sees it or not
    PlaceNeedsHealer,        // VP16: ... and left also when the healer does not see the bot anyway
    PlaceAsksEachStep,       // VP16: the healer's sight of it is asked in each step
    ReachWhileHidden,        // VP17: behind cover the reach, the place or the path calls the bot out
    HoldsWhileHidden,        // VP17: ... and a cast refused on the way there stops it in the caster's sight
    StepOutStaysStruck,      // VP18b: a bot that steps out for a control begins no step back
    AlwaysServed,            // AX16: every grant counts as served
    RingIgnoresReach,        // AX16: the way out of an enemy's reach may end outside the bot's own
    RowWayWakes,             // AX16: a path to a row's point leads through the keep-outs
    FlatInWater,             // WM12b: in water too the yards to a unit are measured flat
    WakeToldAgain,           // BE2a: a creature whose circle the bot is in is told at every look
    WakeMissesJoin           // BE2a: a creature that joins between two looks has no row of the bot's coming
};

inline Mutant mutant = Mutant::None;
#endif

enum class Role : std::uint8_t
{
    Melee,   // melee damage: its place is behind the target
    Tank,    // its place turns the enemy away from the group
    Ranged,  // keeps out of the enemy's reach while that gains
    Healer   // its reach is to the patient; keeps out of the enemy's reach while that gains
};

// What an area's harm comes from
enum class AreaSource : std::uint8_t
{
    Ground,
    Pulse,  // an enemy's running aura (AZ9)
    Death   // an enemy's death
};

// A harmful area: on the ground (FP6), or around an enemy (AZ9). Which areas exist and how often they are searched is
// the caller's
struct Area
{
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;
    float damagePerSecond = 0.0f;  // to this bot, standing in it
    float z = 0.0f;                // read in water alone, as every height of an entry
    AreaSource source = AreaSource::Ground;
};

struct Facts
{
    std::uint32_t nowMs = 0;
    // I-FP4: whether Fight has entries at all
    bool inFight = false;
    bool dead = false;
    bool flees = false;        // the flight from a lost fight runs
    bool stays = false;        // the bot was told to stay
    bool cannotOrder = false;  // FP4: a vehicle, water or no mesh: the layer orders nothing here
    // WM12b: the water rule moves the bot (Steering::MeasuresInSpace): the yards to a unit and the reach are in space,
    // and no height is out of reach by itself. On land they are flat, the reach shortened by the height (FlatReach)
    bool inSpace = false;
    // The bot
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float speed = 0.0f;     // its allowed speed now
    float health = 0.0f;    // hit points now
    float petYards = 0.0f;  // as SteeringRules::Bot::petYards
    Role role = Role::Melee;
    // FightReach: its anchor, the target (a healer's: the patient), 0 for none; its yards, the role's or another a
    // table names for a state (spec::OptionRole)
    std::uint64_t targetId = 0;
    float reach = 0.0f;
    // CF.122: the reach is a melee reach (one the melee reach action named; with none named, a Melee or Tank role's)
    bool reachMelee = false;
    // FP4: the approach is a path when the target is out of sight, higher or lower than the reach allows, or the
    // straight line to it has no floor (and beyond FAR_YARDS, measured here)
    bool targetInSight = true;
    bool heightOutOfReach = false;
    bool straightHasNoFloor = false;
    // AX16: a path to the place's or the back row's point runs: it has the bot as an approach's path does
    bool rowPath = false;
    // VP2: the next WAY_SECONDS of the path that runs for Fight, the bot's own point first; none while none runs
    std::array<Point, WAY_MAX> way{};
    std::size_t wayCount = 0;
    // The near picture as the layer's Decide gets it, and per unit whether it fights the bot or its group
    Unit const* units = nullptr;
    std::size_t unitCount = 0;
    bool const* fightsUs = nullptr;
    // FP6
    Area const* areas = nullptr;
    std::size_t areaCount = 0;
    // FightHold: its own spell prepares with a cast time, or a channel that movement breaks runs (read from the spell);
    // and how long ago a row was refused only because the bot moved
    bool casting = false;
    std::uint32_t sinceMoveRefusedMs = NEVER_MS;
    // FightPlace: today's conditions for it (the caller's); a tank's: the direction from the target to its group
    bool placeWanted = false;
    float groupAngle = 0.0f;
    // FightBack: the enemy whose reach the bot keeps out of (BackPick), 0 for none,
    // and its strike reach against the bot
    std::uint64_t enemyId = 0;
    float enemyReach = 0.0f;
    // ... whether that enemy casts now (a caster that casts stands, F7), and whether the table executor refused a row
    // of the bot's own just now because the bot stands closer than the spell's least range (AU60a)
    bool enemyCasts = false;
    bool needsDistance = false;
    // ... AU60c: whether it can move now; its run speed now and without a slow; whether what holds it is a root or stun
    // that can end; what remains of the slow in force (NO_END_SECONDS: slow by nature or for good)
    bool enemyMoves = true;
    float enemySpeed = RUN_SPEED;
    float enemyFreeSpeed = RUN_SPEED;
    bool enemyHoldEnds = false;
    float slowLeftSeconds = NO_END_SECONDS;
    // ... the bot's next cast, whether the fight is hard (HardFight), and whether that enemy is a player or a player's
    // pet
    float nextCastSeconds = CAST_SECONDS;
    float globalSeconds = 0.0f;  // what is left of the bot's global cooldown (an instant on the walk): no cast begins
    bool hardFight = false;
    bool enemyIsPlayers = false;
    // FP2: the rows' permissions (a veto switches one off)
    bool allowDanger = true;
    bool allowReach = true;
    bool allowPlace = true;
    bool allowBack = true;
    // VP17: the bot hides from a cast (FightStandRules' stopsReach of the last step): out of sight is where it wants to
    // be, so no path, reach or place, and no hold for a refused cast. Danger, its own cast, the drops and the back stay
    bool standHolds = false;
    // VP18b: ... but it only steps out for a control: a step back from an enemy begins all the same, and ends that
    bool standYields = false;
    // FP3: another source of the layer holds entries (then everything is as today); a movement that is not the
    // layer's own runs (BotMotionRules::OtherMoves), whether it ends by itself (a point; a follow or chase does not),
    // how long it has run; how long ago other code moved or stopped the bot
    bool otherSource = false;
    bool foreignMoves = false;
    bool foreignEnds = true;
    std::uint32_t foreignMs = 0;
    std::uint32_t sinceForeignStopMs = NEVER_MS;
};

// CF.122's walk to a melee reach: its anchor and reach, the fewest yards beyond the reach so far, the last step's time,
// the time of the steps no cast held since the last gain, and whether the bound ended it
struct Walk
{
    std::uint64_t anchor = 0;
    float reach = 0.0f;
    float bestBeyond = 0.0f;
    std::uint32_t lastMs = 0;
    std::uint32_t uncastMs = 0;
    bool gaveUp = false;
};

// AU60c: FightBack's step from an enemy that cannot keep up: the enemy, the distance it goes to (0: none under way),
// when it began; and when the last one ended
struct BackStep
{
    std::uint64_t enemyId = 0;
    float yards = 0.0f;
    std::uint32_t beganMs = 0;
    bool ended = false;
    std::uint32_t endedMs = 0;
    float heldYards = 0.0f;  // how far from an enemy that could not move the last step ended; 0 once he moves
};

// VP2: harmful areas while the approach is a path: since when they hold it up (the exit and the wait); the way the
// path had where the bot waits, and the target's place then; whether the bot crosses, whether it is inside,
// and since when it does the later of the two
struct Edge
{
    bool on = false;
    std::uint32_t fromMs = 0;
    bool waits = false;
    std::array<Point, WAY_MAX> way{};
    std::size_t wayCount = 0;
    bool targetKnown = false;
    Point target;
    bool crosses = false;
    bool inside = false;
    std::uint32_t crossMs = 0;
};

// What the rule keeps between steps: FightPlace's tries on the target; the walk to a melee reach; FightBack's step;
// the areas on a path
struct Memory
{
    std::uint64_t targetId = 0;
    bool trying = false;
    float tryAngle = 0.0f;
    std::uint8_t failed = 0;
    bool resting = false;
    std::uint32_t restEndsMs = 0;
    Walk walk;
    BackStep back;
    // VP14a: the enemy the bot last went back from, and when; the enemy a step from which cost the target's sight, and
    // when
    std::uint64_t backsFrom = 0;
    std::uint32_t backsMs = 0;
    std::uint64_t blindFrom = 0;
    std::uint32_t blindMs = 0;
    Edge edge;
};

enum class Why : std::uint8_t
{
    Entries,      // the entries are Fight's order (there may be none)
    Ended,        // no fight, dead, a flight or "stay": no entries (I-FP4)
    CannotOrder,  // FP4: the layer orders nothing here
    Path,         // FP4: the approach is a path, and no area goes before it (VP2); the movement action orders it
    ForeignMove,  // FP3: a movement that is not the layer's has the bot
    ForeignStop   // FP3: so has a foreign stop, for FOREIGN_STOP_MS
};

// The `Steer` row of a step that had a latched row on and no entries (awareness-5 AX5): "fight " and the why's word
constexpr char const* WhyRowSource(Why why)
{
    switch (why)
    {
        case Why::Entries:
            return "fight entries";
        case Why::Ended:
            return "fight ended";
        case Why::CannotOrder:
            return "fight cannotorder";
        case Why::Path:
            return "fight path";
        case Why::ForeignMove:
            return "fight foreignmove";
        case Why::ForeignStop:
            return "fight foreignstop";
    }
    return "fight ?";
}

constexpr std::string_view WhyWord(Why why) { return std::string_view(WhyRowSource(why)).substr(6); }

// AX16: who moves the bot for a row an action switched on
enum class Mover : std::uint8_t
{
    Layer,  // the row is served, or no step has judged it yet
    Path,   // the action orders a path
    Nobody  // the row moves nothing: other rows of the action's engine go on
};

// What the last step did with a row
struct RowStep
{
    bool ran = false;      // a step ran since the row went on
    Why why = Why::Ended;  // that step's
    bool held = false;     // it had an entry for the row
    bool closed = false;   // ... which is broken, without progress for SteeringRules::NO_PROGRESS_MS
    bool casting = false;  // the bot's own cast holds it
};

// The reach row (`approach`) gives far and hidden targets to its action's path (FP4). The place and the back row leave
// those to it, and ask for a path of their own only where the ground refuses every direction that gains. A reach the
// layer walks to and does not get to stays its own: a path would lead through the keep-outs that close the way
inline Mover MoverOf(bool approach, RowStep const& step)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::AlwaysServed)
        return Mover::Layer;
#endif
    if (!step.ran)
        return Mover::Layer;
    if (approach)
        return step.why == Why::Path || step.why == Why::CannotOrder ? Mover::Path : Mover::Layer;
    if (step.why != Why::Entries || !step.held)
        return Mover::Nobody;
    return step.closed && !step.casting ? Mover::Path : Mover::Layer;
}

// AX16: the back row's point where the layer finds no way: the nearest reachable of RING_POINTS round the enemy, beyond
// its strike reach and within the bot's own of its target. The first lies on the bot's side, the others follow by turns
// to its left and right, so they come nearest first. `reachable`: bool(Point), a path search
template <class Reachable>
bool RingPick(Point bot, Point enemy, float enemyReach, Point target, float reach, Reachable const& reachable,
              Point& out)
{
    Point const side = SteeringRules::Sub(bot, enemy);
    float const first = std::atan2(side.y, side.x);
    float const yards = enemyReach + RING_YARDS;
    for (std::size_t i = 0; i < RING_POINTS; ++i)
    {
        float const turn = SteeringRules::TWO_PI / static_cast<float>(RING_POINTS) * static_cast<float>((i + 1) / 2);
        float const angle = first + (i % 2 ? turn : -turn);
        Point const at{enemy.x + yards * std::cos(angle), enemy.y + yards * std::sin(angle)};
        bool inReach = SteeringRules::Length(SteeringRules::Sub(at, target)) <= reach;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        inReach = inReach || mutant == Mutant::RingIgnoresReach;
#endif
        if (!inReach || !reachable(at))
            continue;
        out = at;
        return true;
    }
    return false;
}

// AX16: a path to a row's point has the bot in place of the layer's keep-outs, so it must keep them itself: whether
// `way` (the bot's place first) comes nearer a creature that is not in the fight than its keep-out and than the bot now
inline bool WayWakes(Facts const& f, Point const* way, std::size_t count)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::RowWayWakes)
        return false;
#endif
    for (std::size_t u = 0; count && f.units && u < std::min(f.unitCount, SteeringRules::UNITS_MAX); ++u)
    {
        Unit const& unit = f.units[u];
        Point centre;
        float range = 0.0f;
        if ((f.fightsUs && f.fightsUs[u]) || unit.id == f.targetId || unit.id == f.enemyId ||
            !SteeringRules::KeepOutOf(unit, f.petYards, centre, range))
            continue;
        float const now = SteeringRules::Length(SteeringRules::Sub(way[0], centre));
        float const least = std::min(range, now) - SteeringRules::KEPT_YARDS;
        for (std::size_t i = 1; i < count; ++i)
            if (SteeringRules::SegmentMin(SteeringRules::Sub(way[i - 1], centre), SteeringRules::Sub(way[i], centre)) <
                least)
                return true;
    }
    return false;
}

// BE2a: the record of who woke whom in a dungeon. A creature that is not in the fight is marked when the bot first sees
// it; the bot's coming into its circle is told once per creature and fight, and so is the creature's joining the fight
constexpr std::size_t WAKES_MAX = 64;  // creatures marked in one fight; more are not told
constexpr float WAKE_IN_YARDS = 1.0f;  // this deep in the circle: the layer's own steps end on its edge

enum class WakeWord : std::uint8_t
{
    Inside,  // the bot was in the circle when its fight began
    Came,    // the bot came into the circle
    Joined,  // the creature joined the fight
    Chosen   // ... and the bot had it as its target or its enemy before
};

struct WakeMark
{
    std::uint64_t id = 0;
    float range = 0.0f;  // the circle as last seen; 0: none
    bool chosen = false;
    bool told = false;
    bool joined = false;
};

struct WakeMemory
{
    bool started = false;
    std::array<WakeMark, WAKES_MAX> marks{};
    std::size_t count = 0;
};

struct Wake
{
    WakeWord word = WakeWord::Came;
    std::size_t unit = 0;  // its index in Facts::units
};

using WakeList = std::array<Wake, 2 * SteeringRules::UNITS_MAX>;

// One look at the near picture: what there is to tell, in `out`. Returns how many
inline std::size_t TakeWakes(Facts const& f, WakeMemory& m, WakeList& out)
{
    std::size_t told = 0;
    Point const bot{f.x, f.y};
    for (std::size_t u = 0; f.units && u < std::min(f.unitCount, SteeringRules::UNITS_MAX); ++u)
    {
        Unit const& unit = f.units[u];
        if (unit.player || unit.side != SteeringRules::Side::Enemy)
            continue;
        bool const ours = f.fightsUs && f.fightsUs[u];
        WakeMark* const end = m.marks.data() + m.count;
        WakeMark* mark = std::find_if(m.marks.data(), end, [&unit](WakeMark const& one) { return one.id == unit.id; });
        if (mark == end)
        {
            // In the fight before the bot saw it idle: nothing is known of its waking
            if (ours || unit.aggroReach <= 0.0f || m.count == WAKES_MAX)
                continue;
            mark->id = unit.id;
            ++m.count;
        }
        if (mark->joined)
            continue;
        if (!ours)
        {
            Point centre;
            float range = 0.0f;
            bool const circle = SteeringRules::KeepOutOf(unit, f.petYards, centre, range);
            mark->range = circle ? range : 0.0f;
            mark->chosen = mark->chosen || unit.id == f.targetId || unit.id == f.enemyId;
            bool again = false;
#ifdef FIGHT_PLACE_RULES_MUTANTS
            again = mutant == Mutant::WakeToldAgain;
#endif
            if (!circle || mark->chosen || (mark->told && !again) ||
                SteeringRules::Length(SteeringRules::Sub(bot, centre)) >= range - WAKE_IN_YARDS)
                continue;
            mark->told = true;
            out[told++] = {m.started ? WakeWord::Came : WakeWord::Inside, u};
            continue;
        }
        // It joined since the last look; the bot may have come in since then too
        bool came = !mark->told && !mark->chosen &&
                    SteeringRules::Length(SteeringRules::Sub(bot, {unit.x, unit.y})) < mark->range;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        came = came && mutant != Mutant::WakeMissesJoin;
#endif
        if (came)
            out[told++] = {WakeWord::Came, u};
        mark->joined = true;
        out[told++] = {mark->chosen ? WakeWord::Chosen : WakeWord::Joined, u};
    }
    m.started = true;
    return told;
}

// The flat yards between the centres that give `distance` between the bodies in 3D at a height difference of `dz`, less
// a margin: the engine tests with a strict bound. A height the distance cannot bridge gives the margin alone, which the
// step's height test sends to the path (FP4)
inline float FlatReach(float distance, float bodies, float dz, float margin)
{
    float const reach = distance + bodies;
    float const flat2 = reach * reach - dz * dz;
    return std::max((flat2 > 0.0f ? std::sqrt(flat2) : 0.0f) - margin, margin);
}

struct Result
{
    Why why = Why::Ended;
    std::size_t count = 0;
    std::size_t lost = 0;  // entries that found no room, the farthest units' first
    bool inReach = false;
    std::uint8_t dangerRows = 0;
    bool covered = false;  // the areas cover the whole reach region
    bool stays = false;    // ... and the bot would live LIVE_SECONDS there: their rows sit at FightKeepLow
    float liveSeconds = 0.0f;
    std::uint8_t lifted = 0;   // keep-outs re-ranked at FightKeepLow
    bool placeYields = false;  // CF.114: a point move of other code ended the place row
    bool walkFirst = false;    // CF.122: the cast gate refuses the casts a move breaks (the bot walks to melee first)
    bool walkGaveUp = false;   // ... and the bound ended that at this step
    bool pathYields = false;   // VP2: the approach is a path, and the areas go first: the entries lead out or wait
    bool crosses = false;      // VP2: the bot crosses an area: a path that heeds none, or rows at FightKeepLow
    Memory memory;
};

// The casts that wait for a step between two of them: since the first one refused after the bot's last cast
struct CastWait
{
    bool waits = false;
    std::uint32_t fromMs = 0;
};

// Whether the bot's own cast ended since the last step saw it (`castsNow` counts only when that step saw one): the step
// is due at once, before the next cast can begin
inline bool CastEnded(bool sawCast, bool castsNow)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::CastEndNotDue)
        return false;
#endif
    return sawCast && !castsNow;
}

// Whether the layer's last decision goes for a row that only a gap between two casts can serve, or out of a danger
// (awareness-8 BA6: before class actions; instants go on, a cast waits). `broken` and `worstRank`: the highest broken
// row at that decision (SteeringRules::Memory)
inline bool StepsBetweenCasts(SteeringRules::Move move, bool broken, std::uint8_t worstRank)
{
    bool danger = worstRank == Steering::RankValue(Rank::FightDanger);
#ifdef FIGHT_PLACE_RULES_MUTANTS
    danger = danger && mutant != Mutant::DangerStepStops;
#endif
    return SteeringRules::Moves(move) && broken &&
           (danger || worstRank == Steering::RankValue(Rank::Untouchable) ||
            worstRank == Steering::RankValue(Rank::DefaultKeepOut) ||
            worstRank == Steering::RankValue(Rank::FightShift) || worstRank == Steering::RankValue(Rank::FightBack) ||
            worstRank == Steering::RankValue(Rank::StandHide) || worstRank == Steering::RankValue(Rank::StandNear));
}

// A cast was refused because the bot moves: whether the step goes first, so the refusal leaves no hold (FP5): it is one
// between two casts or out of a danger, and the casts have not waited STEP_FIRST_MS yet. The clock starts at the first
// cast refused so; the caller clears it when a cast of the bot's runs and at a fight's begin
inline bool StepGoesFirst(CastWait& wait, SteeringRules::Move move, bool broken, std::uint8_t worstRank,
                          std::uint32_t nowMs)
{
    bool first = StepsBetweenCasts(move, broken, worstRank);
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::RefusalAlwaysHolds)
        return false;
    if (mutant == Mutant::StepFirstAnyRow)
        first = SteeringRules::Moves(move) && broken;
    if (mutant == Mutant::StepEndRestarts && !first)
        wait = CastWait{};
#endif
    if (!first)
        return false;
    if (!wait.waits)
        wait = CastWait{true, nowMs};
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::StepFirstForever)
        return true;
#endif
    return nowMs - wait.fromMs < STEP_FIRST_MS;
}

inline float AngleApart(float a, float b) { return std::fabs(std::remainder(a - b, SteeringRules::TWO_PI)); }

inline Unit const* Find(Facts const& f, std::uint64_t id)
{
    for (std::size_t u = 0; id && f.units && u < f.unitCount; ++u)
        if (f.units[u].id == id)
            return &f.units[u];
    return nullptr;
}

inline Entry Row(Kind kind, Rank rank, float range)
{
    Entry entry;
    entry.kind = kind;
    entry.range = range;
    entry.rank = Steering::RankValue(rank);
    return entry;
}

inline void Put(Result& r, Entry const& entry, Entry* out, std::size_t outMax)
{
    if (r.count < outMax)
        out[r.count++] = entry;
    else
        ++r.lost;
}

// The reach region's samples around its anchor: the centre and the rings, the outer one at OUTER_RING of the reach
inline void ReachSamples(Point at, float reach, std::array<Point, REACH_SAMPLES>& out)
{
    std::size_t n = 0;
    out[n++] = at;
    for (std::size_t ring = 0; ring < RING_SAMPLES.size(); ++ring)
    {
        float const radius =
            reach * OUTER_RING * static_cast<float>(ring + 1) / static_cast<float>(RING_SAMPLES.size());
        float const step = SteeringRules::TWO_PI / static_cast<float>(RING_SAMPLES[ring]);
        for (std::size_t k = 0; k < RING_SAMPLES[ring]; ++k)
        {
            float const angle = step * (static_cast<float>(k) + 0.5f * static_cast<float>(ring % 2));
            out[n++] = {at.x + radius * std::cos(angle), at.y + radius * std::sin(angle)};
        }
    }
}

// FightPlace's direction from the target: behind it for melee damage, away from the group for a tank
inline float PlaceAngle(Facts const& f, Unit const& target)
{
    return (f.role == Role::Tank ? f.groupAngle : target.facing) + PI;
}

// FightPlace's disc: its centre's yards from the target on the place's side, and its radius
inline void PlaceDisc(float reach, float& out, float& radius)
{
    out = reach * PLACE_CENTRE_SHARE;
    radius = reach * PLACE_RADIUS_SHARE;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::PlaceTouchesTarget)
        out = radius = reach * 0.5f;
#endif
}

// The disc's centre
inline Point PlaceCentre(Facts const& f, Unit const& target, float& radius)
{
    float const angle = PlaceAngle(f, target);
    float out = 0.0f;
    PlaceDisc(f.reach, out, radius);
    return {target.x + out * std::cos(angle), target.y + out * std::sin(angle)};
}

// How far the unit lies above the bot, where yards are measured in space; 0 on land
inline float HeightTo(Facts const& f, Unit const& unit)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::FlatInWater)
        return 0.0f;
#endif
    return f.inSpace ? unit.z - f.z : 0.0f;
}

// The yards between the bot and the unit: flat on land, in space in water
inline float YardsTo(Facts const& f, Unit const& unit)
{
    float const flat = SteeringRules::Length(SteeringRules::Sub(Point{unit.x, unit.y}, Point{f.x, f.y}));
    float const height = HeightTo(f, unit);
    return height == 0.0f ? flat : std::hypot(flat, height);
}

// The last look at whether the healer would lose the bot at its place (positioning VP16)
struct HealerLook
{
    std::uint64_t targetId = 0;
    std::uint32_t atMs = 0;
    bool loses = false;
};

// Whether a melee bot leaves the place behind its target alone, because its healer sees it now and would not see it
// there (positioning INTERFACE.md section 1.10). Asked while the row is wanted: nothing in the place, else at most
// every SIGHT_RECHECK_MS. `asks`: bool SeesPlace(Point), bool SeesBot(), a ray each, the second only when the first
// says no. The reach knows nothing of it
template <class Asks>
bool PlaceLosesHealer(Facts const& f, Unit const& target, HealerLook& look, Asks const& asks)
{
    if (f.role != Role::Melee)
        return false;
    float radius = 0.0f;
    Point const centre = PlaceCentre(f, target, radius);
    if (SteeringRules::Length(SteeringRules::Sub(Point{f.x, f.y}, centre)) <= radius + PLACE_SLACK_YARDS)
        return false;
    bool due = look.targetId != target.id || f.nowMs - look.atMs >= SteeringRules::SIGHT_RECHECK_MS;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    due = due || mutant == Mutant::PlaceAsksEachStep;
#endif
    if (due)
    {
        look = HealerLook{target.id, f.nowMs, !asks.SeesPlace(centre) && asks.SeesBot()};
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::PlaceNeedsHealer)
            look.loses = !asks.SeesPlace(centre);
        if (mutant == Mutant::PlaceForgetsHealer)
            look.loses = false;
#endif
    }
    return look.loses;
}

// FightPlace's tries (FP5): whether the row is on this step, the memory moved on
inline bool PlaceOn(Facts const& f, Unit const& target, Memory& m)
{
    if (m.resting && !SteeringRules::Ended(m.restEndsMs, f.nowMs))
        return false;
    m.resting = false;
    float const angle = PlaceAngle(f, target);
    float radius = 0.0f;
    Point const centre = PlaceCentre(f, target, radius);
    if (SteeringRules::Length(SteeringRules::Sub(Point{f.x, f.y}, centre)) <= radius + PLACE_SLACK_YARDS)
    {
        m.trying = false;
        m.failed = 0;
        return true;
    }
    if (!m.trying || AngleApart(angle, m.tryAngle) <= PLACE_TURN_RADIANS)
    {
        m.tryAngle = m.trying ? m.tryAngle : angle;
        m.trying = true;
        return true;
    }
    m.tryAngle = angle;
    if (++m.failed < PLACE_TRIES)
        return true;
    m.trying = false;
    m.failed = 0;
    m.resting = true;
    m.restEndsMs = f.nowMs + PLACE_REST_MS;
    return false;
}

// FightPlace's condition (FP5: today's set behind and tank face, read from the target): it stands within the bot's
// melee range; a melee bot's target is after somebody else, a tank's after the tank with a group to turn it from
inline bool PlaceWanted(Role role, bool targetStands, bool inMelee, bool targetAfterBot, bool groupSeen)
{
    if (!targetStands || !inMelee)
        return false;
    if (role == Role::Tank)
        return targetAfterBot && groupSeen;
    return role == Role::Melee && !targetAfterBot;
}

// How a unit fights, as an observer sees it (VP4): by its class or kind, and Close by where it stands
enum class Style : std::uint8_t
{
    Melee,
    Range,
    Close  // a kind that fights either way: melee once it stands within its strike reach of the bot
};

// A unit the bot perceives, for BackPick: an enemy in the fight or the bot's selected target
struct Attacker
{
    std::uint64_t id = 0;
    float yards = 0.0f;  // between the centres
    float reach = 0.0f;  // its strike reach against the bot
    bool afterBot = false;
    Style style = Style::Melee;
};

// The one name of the enemy FightBack keeps out of (FP5, VP4): offer each attacker and the selected target, in any
// order, then ask Enemy. A ranged bot's: the nearest melee attacker that is after it, else its target; the target also
// while the bot stands in the target's reach and in no such attacker's. A healer's: its nearest attacker, else its
// target. None for the place roles. While a step from an enemy still after the bot is under way, that enemy
struct BackPick
{
    Role role = Role::Ranged;
    std::uint64_t selected = 0;
    std::uint64_t last = 0;      // the answer before: a Close unit in it still counts as melee while it stands off
    std::uint64_t stepFrom = 0;  // the enemy of the step under way, 0 for none

    std::uint64_t chaser = 0;
    float chaserYards = std::numeric_limits<float>::max();
    bool chaserReaches = false;
    bool selectedReaches = false;
    bool stepHolds = false;

    void Offer(Attacker const& unit)
    {
        bool const reaches = unit.yards <= unit.reach + BACK_MARGIN_YARDS;
        selectedReaches = selectedReaches || (unit.id == selected && reaches);
        bool counts = unit.afterBot;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        counts = counts || mutant == Mutant::BackFromAnybodys;
#endif
        if (role == Role::Ranged)
        {
            bool melee = unit.style == Style::Melee || (unit.style == Style::Close && (reaches || unit.id == last));
#ifdef FIGHT_PLACE_RULES_MUTANTS
            melee = melee || mutant == Mutant::BackFromCasters;
#endif
            counts = counts && melee && unit.yards <= CHASER_YARDS;
        }
        if (!counts)
            return;
        stepHolds = stepHolds || (stepFrom && unit.id == stepFrom);
        if (unit.yards >= chaserYards)
            return;
        chaser = unit.id;
        chaserYards = unit.yards;
        chaserReaches = reaches;
    }

    std::uint64_t Enemy() const
    {
        if (role != Role::Ranged && role != Role::Healer)
            return 0;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::BackTargetOnly && role == Role::Ranged)
            return selected;
#endif
        if (stepHolds)
            return stepFrom;
        if (!chaser || (role == Role::Ranged && selectedReaches && !chaserReaches))
            return selected;
        return chaser;
    }
};

// VP4: whether a leap away from the target serves against a chaser that is not the target: it must end out of the
// chaser's reach and keep the target within the bot's own reach (a target already beyond it no farther). Centre yards
inline bool LeapServes(float chaserAfter, float chaserReach, float targetNow, float targetAfter, float reach)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::LeapsAnywhere)
        return true;
#endif
    return chaserAfter > chaserReach + BACK_MARGIN_YARDS && targetAfter <= std::max(reach, targetNow);
}

// VP4: whether an enemy player (or its pet) can hurt the bot: perceived, allowed to attack it, and not so low that
// its level is grey to the bot
inline bool PlayerCanHurt(bool perceived, bool mayAttack, int level, int greyLevel)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::HardByUnseen)
        perceived = true;
#endif
    return perceived && mayAttack && level > greyLevel;
}

// VP4: a hard fight (AU.22): one the bot expects to end badly, by a judged fight's forecast, or one with an enemy
// player that can hurt it. No forecast is asked about players
inline bool HardFight(bool judged, float stayEnd, bool playerCanHurt)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::HardOnlyJudged)
        playerCanHurt = false;
#endif
    return playerCanHurt || (judged && static_cast<double>(stayEnd) < HARD_FIGHT_SHARE);
}

// FightBack's step from an enemy that is after the bot and cannot keep up with it, held or slower (AU60c, "kiting";
// awareness-4 INTERFACE.md §8): the bot walks far enough for its next cast to end before the enemy is back. A step is
// judged once, where it begins, keeps its distance and ends there; the next begins a cast later. Terms: yards are
// centre distances, `apart` the one now, `least` the enemy's reach and BACK_MARGIN_YARDS

// The speed the enemy follows at now
inline float FollowSpeed(Facts const& f) { return f.enemyMoves ? f.enemySpeed : 0.0f; }

// The speed it comes back at during the bot's cast. Damage breaks a root, so a hold that can end counts as over
inline float ReturnSpeed(Facts const& f)
{
    if (FollowSpeed(f) > 0.0f)
        return FollowSpeed(f);
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::BackTrustsRoot)
        return 0.0f;
#endif
    return f.enemyHoldEnds ? f.enemyFreeSpeed : 0.0f;
}

// AX20: a slow of the bot's still in flight, noted where its cast ended
struct SlowFlight
{
    std::uint64_t target = 0;
    std::uint32_t spell = 0;
    std::int32_t durationMs = 0;
    std::int32_t leftMs = 0;  // of the bot's own aura of that spell on the target then
    std::uint32_t atMs = 0;
};

// The slow left a step counts on: `auraSeconds` of the slow in force on `enemy` (NO_END_SECONDS: none that ends), or
// the whole new one until it landed (the bot's own aura then lasts longer than at the cast, `auraMs`) or missed
inline float SlowLeftSeconds(float auraSeconds, SlowFlight const& flight, std::uint64_t enemy, std::int32_t auraMs,
                             std::uint32_t sinceMs)
{
    bool ends = sinceMs >= SLOW_FLIGHT_MS;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    ends = ends && mutant != Mutant::BackSlowNeverLands;
#endif
    if (flight.target != enemy || ends || auraMs > flight.leftMs)
        return auraSeconds;
    return std::max(auraSeconds, static_cast<float>(flight.durationMs) / 1000.0f);
}

// The direction away from the enemy; on top of it, away from its home. In space its flat part: AwayRise is the rest
inline Point AwayFrom(Facts const& f, Unit const& enemy, float apart)
{
    Point away = SteeringRules::Sub(Point{f.x, f.y}, Point{enemy.x, enemy.y});
    if (apart <= SteeringRules::REACH_SLACK_YARDS)
        away = SteeringRules::Sub(Point{f.x, f.y}, Point{enemy.homeX, enemy.homeY});
    else if (HeightTo(f, enemy) != 0.0f)
        return SteeringRules::Scale(away, 1.0f / apart);
    float const length = SteeringRules::Length(away);
    return length > SteeringRules::REACH_SLACK_YARDS ? SteeringRules::Scale(away, 1.0f / length) : Point{1.0f, 0.0f};
}

// How far each yard of that direction rises
inline float AwayRise(Facts const& f, Unit const& enemy, float apart)
{
    return apart > SteeringRules::REACH_SLACK_YARDS ? -HeightTo(f, enemy) / apart : 0.0f;
}

// The yards between the bot and its target after a walk of so many seconds: a target that is the enemy follows with it
inline float TargetYardsAfter(Facts const& f, Unit const& target, Unit const& enemy, Point away, float rise,
                              float seconds)
{
    Point const at{target.x, target.y};
    Point const then =
        target.id == enemy.id ? SteeringRules::Add(at, SteeringRules::Scale(away, FollowSpeed(f) * seconds)) : at;
    Point const bot = SteeringRules::Add(Point{f.x, f.y}, SteeringRules::Scale(away, f.speed * seconds));
    float const flat = SteeringRules::Length(SteeringRules::Sub(bot, then));
    float const opens = target.id == enemy.id ? f.speed - FollowSpeed(f) : f.speed;
    float const height = rise * opens * seconds - HeightTo(f, target);
    return height == 0.0f ? flat : std::hypot(flat, height);
}

// The distance at which a step begun now ends; 0 for no step
inline float BackYards(Facts const& f, Unit const& target, Unit const& enemy, float apart)
{
    using SteeringRules::Dot;
    using SteeringRules::Sub;
    float const least = f.enemyReach + BACK_MARGIN_YARDS;
    float const follows = FollowSpeed(f);
    float const gain = f.speed - follows;  // the yards the walk opens in a second
    if (gain <= 0.0f)
        return 0.0f;
    float const back = ReturnSpeed(f) * f.nextCastSeconds;
    float const full = least + back;
    Point const bot{f.x, f.y};
    Point const at{target.x, target.y};
    Point const away = AwayFrom(f, enemy, apart);
    float const rise = AwayRise(f, enemy, apart);

    // What fits: the yards a step opens, the time the casts wait for it, the bot's own reach
    float opens = BACK_STEP_YARDS;
    float seconds = static_cast<float>(STEP_FIRST_MS) / 1000.0f;
    float reach = f.reach;
    float walkSpeed = gain;
    bool all = false;
    bool pays = false;
    bool hard = f.hardFight;
    bool fromPlayer = f.enemyIsPlayers;
    bool endsInReach = false;
    bool shortens = follows <= 0.0f;
    float slowLeft = f.slowLeftSeconds;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    constexpr float NO_LIMIT = 1.0e6f;
    opens = mutant == Mutant::BackIgnoresStep ? NO_LIMIT : opens;
    seconds = mutant == Mutant::BackIgnoresWait ? NO_LIMIT : seconds;
    reach = mutant == Mutant::BackIgnoresReach ? NO_LIMIT : reach;
    walkSpeed = mutant == Mutant::BackWalksAlone ? f.speed : walkSpeed;
    all = mutant == Mutant::BackHardSkipsLimits && hard;
    pays = mutant == Mutant::BackIgnoresPays;
    hard = hard && mutant != Mutant::BackIgnoresHard;
    fromPlayer = fromPlayer || mutant == Mutant::BackLongFromCreatures;
    endsInReach = mutant == Mutant::BackEndsInReach;
    shortens = shortens || mutant == Mutant::BackShortensMoving;
    slowLeft = mutant == Mutant::BackIgnoresSlowEnd ? NO_LIMIT : slowLeft;
#endif
    float const most = apart + std::min(opens, seconds * walkSpeed);
    auto const fits = [&](float yards)
    {
        float const walk = (yards - apart) / walkSpeed;
        return all || (yards <= most && TargetYardsAfter(f, target, enemy, away, rise, walk) <= reach);
    };
    // A hard fight takes all a step from a player can open, whether or not it covers the next cast: the yards are a
    // runner's head start and room for instants (one against one, 2026-12-23: +2.2 +- 2.4 points of health; beside the
    // hold on an attacker at hand +3.4 +- 3.0). Not from a creature: a group's tank would have to follow it
    if (hard && fromPlayer && (most > least || endsInReach) && fits(most))
        return most;
    if (shortens)
    {
        if (fits(full))
            return full;
        // As far as the straight way stays in the bot's reach
        Point const from = Sub(bot, at);
        float const above = -HeightTo(f, target);
        float const along = Dot(from, away) + above * rise;
        float const root = along * along - Dot(from, from) - above * above + reach * reach;
        float const leaves = root > 0.0f ? std::sqrt(root) - along - SteeringRules::REACH_SLACK_YARDS : 0.0f;
        float const yards = std::min({full, most, apart + leaves});
        return yards > least && fits(yards) ? yards : least;
    }
    float const walk = (full - apart) / walkSpeed;
    if (!fits(full) || slowLeft < walk + f.nextCastSeconds)
        return 0.0f;
    // The time the enemy then needs to be back is at least the walk; a hard fight skips this test only
    pays = pays || full - f.enemyReach >= follows * walk;
    return pays || hard ? full : 0.0f;
}

// Where a step that is over goes on to while the global cooldown runs, for the bot could only stand and wait for the
// enemy; 0: it ends. So far that the next cast, begun when the cooldown is over, ends before the enemy is back
inline float GlobalYards(Facts const& f, Unit const& target, Unit const& enemy, float apart, std::uint32_t sinceMs)
{
    float seconds = std::min(f.globalSeconds, GLOBAL_SECONDS);
    bool bounded = sinceMs >= STEP_FIRST_MS + static_cast<std::uint32_t>(GLOBAL_SECONDS * 1000.0f);
    bool limits = true;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    seconds = mutant == Mutant::BackStandsInGlobal ? 0.0f : seconds;
    bounded = bounded && mutant != Mutant::BackGlobalForever;
    limits = mutant != Mutant::BackGlobalSkipsLimits;
#endif
    float const follows = FollowSpeed(f);
    if (seconds <= 0.0f || bounded || follows >= f.speed)
        return 0.0f;
    float const back = ReturnSpeed(f) * f.nextCastSeconds;
    float const yards =
        std::min(apart + (f.speed - follows) * seconds, f.enemyReach + BACK_MARGIN_YARDS + back + follows * seconds);
    if (apart + SteeringRules::KEPT_YARDS >= yards)
        return 0.0f;
    Point const away = AwayFrom(f, enemy, apart);
    float const rise = AwayRise(f, enemy, apart);
    float const walk = (yards - apart) / (f.speed - follows);
    bool const fits = TargetYardsAfter(f, target, enemy, away, rise, walk) <= f.reach;
    return fits || !limits ? yards : 0.0f;
}

// The step under way ends here
inline void EndBack(BackStep& step, std::uint32_t nowMs)
{
    if (step.yards <= 0.0f)
        return;
    float const heldYards = step.heldYards;
    step = BackStep{};
    step.ended = true;
    step.endedMs = nowMs;
    step.heldYards = heldYards;
}

// The step's distance while one is under way, 0 for none, the memory moved on
inline float KeepBack(Facts const& f, Unit const& target, Unit const& enemy, BackStep& step)
{
    float const apart = YardsTo(f, enemy);
    bool const can = enemy.targetsBot && !f.casting && FollowSpeed(f) < f.speed;
    auto const within = [apart](float yards) { return apart + SteeringRules::KEPT_YARDS < yards; };
    bool const held = FollowSpeed(f) <= 0.0f;
    if (!held)
        step.heldYards = 0.0f;
    if (step.yards > 0.0f)
    {
        bool arrived = !within(step.yards);
#ifdef FIGHT_PLACE_RULES_MUTANTS
        arrived = arrived && mutant != Mutant::BackOutlivesArrival;
        if (mutant == Mutant::BackJudgesAgain)
            step.yards = BackYards(f, target, enemy, apart);
#endif
        std::uint32_t const sinceMs = f.nowMs - step.beganMs;
        bool const here = step.enemyId == f.enemyId && can;
        if (here && !arrived && sinceMs < STEP_FIRST_MS)
            return step.yards;
        float const on = here ? GlobalYards(f, target, enemy, apart, sinceMs) : 0.0f;
        if (on > 0.0f)
            step.yards = on;
        else
        {
            if (held)
                step.heldYards = apart;
            EndBack(step, f.nowMs);
        }
        return step.yards;
    }
    bool rested = !step.ended || static_cast<float>(f.nowMs - step.endedMs) >= f.nextCastSeconds * 1000.0f;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    rested = rested || mutant == Mutant::BackNoPause;
#endif
    // A held enemy player is worth the whole way, not only the way out of his reach: he comes back with a run or a jump
    // (mages one against one, 2026-12-23: 34 % won against 31 %). Not when the bot came nearer again by itself since
    // the last such step, as to its place near cover: the two would take turns while the hold lasts
    float least = f.enemyReach + BACK_MARGIN_YARDS;
    if (f.enemyIsPlayers && f.hardFight && held && !within(step.heldYards))
        least = std::max(least, HELD_YARDS);
    if (!can || !rested || !within(least))
        return 0.0f;
    float const yards = BackYards(f, target, enemy, apart);
    if (!within(yards))
        return 0.0f;
    float const heldYards = step.heldYards;
    step = BackStep{};
    step.heldYards = heldYards;
    step.enemyId = f.enemyId;
    step.yards = yards;
    step.beganMs = f.nowMs;
    return yards;
}

// AU60d: what came of a step of BackYards', for its `Steer` row. Left: the enemy or the fight went
enum class KiteEnd : std::uint8_t
{
    None,
    Cast,     // the bot's next cast went off with the enemy out of its reach
    Reached,  // the enemy was in reach first
    Left,
    Late  // neither came within KITE_WATCH_MS
};

// `here`: the step's enemy is still the one the bot keeps out of; `cast`: a cast (or a channel) of the bot's is over
constexpr KiteEnd KiteEnds(bool walks, bool here, bool inReach, bool cast, std::uint32_t sinceMs)
{
    if (!here)
        return KiteEnd::Left;
    if (walks)
        return KiteEnd::None;
    if (inReach)
        return KiteEnd::Reached;
    if (cast)
        return KiteEnd::Cast;
    return sinceMs >= KITE_WATCH_MS ? KiteEnd::Late : KiteEnd::None;
}
static_assert(KiteEnds(true, false, true, true, 0) == KiteEnd::Left);
static_assert(KiteEnds(true, true, true, false, KITE_WATCH_MS) == KiteEnd::None);
static_assert(KiteEnds(false, true, true, true, 0) == KiteEnd::Reached);
static_assert(KiteEnds(false, true, false, true, 0) == KiteEnd::Cast);
static_assert(KiteEnds(false, true, false, false, KITE_WATCH_MS) == KiteEnd::Late);

// FP2's latch (I-FP4): the rows an action switched on (reach, place, back) with the anchor and the reach it named,
// all of the target selected when they went on
struct Latch
{
    std::uint8_t rows = 0;     // the latched rows' bits
    std::uint64_t target = 0;  // the target selected when they went on
    std::uint64_t anchor = 0;  // the anchor an action named; 0: the selected target
    float reach = 0.0f;        // the reach an action named; 0: the role's
    bool melee = false;        // CF.122: that reach is a melee reach (the melee reach action named it)
};

// A new selection ends the latched rows, and their anchor and reach with them
inline void Select(Latch& latch, std::uint64_t selected)
{
    if (latch.target == selected)
        return;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::LatchOutlivesTarget)
    {
        latch.target = selected;
        return;
    }
#endif
    latch = Latch{};
    latch.target = selected;
}

// ---- VP28: a chaser follows where the enemy was a moment ago ----

constexpr float CHASE_LAG_MS = 300.0f;    // at skill 50
constexpr float CHASE_FADE_YARDS = 6.0f;  // the lag grows from none at the reach to its whole this far beyond it

// The lag at a skill of 0 to 100, from the one at 50
inline std::uint32_t ChaseLagMs(float atFifty, float skill)
{
    return static_cast<std::uint32_t>(std::max(0.0f, atFifty * (1.5f - std::clamp(skill, 0.0f, 100.0f) / 100.0f)));
}

// The last places of the one enemy a bot runs after
struct ChaseView
{
    struct Sample
    {
        std::uint32_t atMs = 0;
        Point at;
        bool moving = false;
        float moveAngle = 0.0f;
    };
    std::uint64_t id = 0;
    std::uint8_t next = 0;
    std::uint8_t count = 0;
    std::array<Sample, 16> samples{};  // one a step, at least 100 ms apart: 1.5 s, 3 s at five a second
};

// Takes the enemy's place now and gives back how the bot sees it: its place and way `lagMs` ago, as old as there is
inline Unit SeenLate(ChaseView& view, Unit unit, std::uint32_t nowMs, std::uint32_t lagMs)
{
    std::size_t const size = view.samples.size();
    if (view.id != unit.id)
        view = ChaseView{.id = unit.id};
    auto const back = [&](std::size_t steps) -> ChaseView::Sample const&
    { return view.samples[(view.next + size - 1 - steps) % size]; };
    // A step may ask twice; a gap longer than the samples' span is a new chase
    if (view.count && nowMs - back(0).atMs > size * 200)
        view.count = 0;
    if (!view.count || nowMs - back(0).atMs >= 100)
    {
        view.samples[view.next] = {nowMs, {unit.x, unit.y}, unit.moving, unit.moveAngle};
        view.next = static_cast<std::uint8_t>((view.next + 1) % size);
        view.count = static_cast<std::uint8_t>(std::min<std::size_t>(view.count + 1u, size));
    }
    std::size_t steps = 0;
    while (steps + 1 < view.count && nowMs - back(steps).atMs < lagMs)
        ++steps;
    ChaseView::Sample const& old = back(steps);
    std::uint32_t const age = nowMs - old.atMs;
    Point at = old.at;
    if (steps && age > lagMs)
    {
        ChaseView::Sample const& newer = back(steps - 1);
        float const part = static_cast<float>(age - lagMs) / static_cast<float>(newer.atMs - old.atMs);
        at = {old.at.x + (newer.at.x - old.at.x) * part, old.at.y + (newer.at.y - old.at.y) * part};
    }
    unit.x = at.x;
    unit.y = at.y;
    unit.moving = old.moving;
    unit.moveAngle = old.moveAngle;
    return unit;
}

// The chased enemy as the reach and the place have it: late, and the less the nearer it is to the bot's reach, so a
// runner just out of reach never looks caught
inline Unit ChasedAt(ChaseView& view, Unit const& unit, Point bot, float reach, std::uint32_t nowMs,
                     std::uint32_t lagMs)
{
    Unit seen = SeenLate(view, unit, nowMs, lagMs);
    float const share = std::clamp((Length(Sub(Point{unit.x, unit.y}, bot)) - reach) / CHASE_FADE_YARDS, 0.0f, 1.0f);
    seen.x = unit.x + (seen.x - unit.x) * share;
    seen.y = unit.y + (seen.y - unit.y) * share;
    if (share < 0.5f)
    {
        seen.moving = unit.moving;
        seen.moveAngle = unit.moveAngle;
    }
    return seen;
}

// An action switches a latched row on for the selected target, with its anchor and reach (0 keeps the last), the reach
// a melee one or not. I-FP7 (AU13): a reach of the other kind than the latched one, on another anchor, is refused
// (false, the latch kept), so its action orders its own path instead of being served on the other reach's anchor
inline bool Allow(Latch& latch, std::uint8_t row, std::uint64_t selected, std::uint64_t anchor, float reach,
                  bool melee = false)
{
    Select(latch, selected);
    bool otherKind = reach > 0.0f && latch.rows && latch.reach > 0.0f && latch.melee != melee && latch.anchor &&
                     anchor != latch.anchor;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::ReachTakesOtherKind)
        otherKind = false;
#endif
    if (otherKind)
        return false;
    latch.rows = static_cast<std::uint8_t>(latch.rows | row);
    if (anchor)
        latch.anchor = anchor;
    if (reach > 0.0f)
    {
        latch.reach = reach;
        latch.melee = melee;
    }
    return true;
}

// CF.120: the extra role's node that named the reach is no longer due: anchor and reach return to the role's, the
// rows stay on
inline void RoleReach(Latch& latch)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::ExtraReachOutlivesNode)
        return;
#endif
    latch.anchor = 0;
    latch.reach = 0.0f;
    latch.melee = false;
}

// CF.122: the same walk: its anchor, and a reach that moved less than PROGRESS_YARDS (a grant's flat yards follow the
// height difference)
inline bool SameWalk(Walk const& walk, std::uint64_t anchor, float reach)
{
    return walk.anchor && walk.anchor == anchor && std::fabs(walk.reach - reach) <= SteeringRules::PROGRESS_YARDS;
}

// CF.122: the bound ended the walk to this anchor and reach (a grant then sets no walk first)
inline bool WalkGivenUp(Memory const& m, std::uint64_t anchor, float reach)
{
    return m.walk.gaveUp && SameWalk(m.walk, anchor, reach);
}

// CF.122: one step of a walk to a melee reach the bot stands `beyond` yd outside. Walk first holds until the steps no
// cast holds gain under PROGRESS_YARDS in NO_PROGRESS_MS; then it stays off until a gain or a new anchor or reach
inline void WalkStep(Facts const& f, float beyond, Walk const& before, Result& r)
{
    Walk& walk = r.memory.walk;
    if (!SameWalk(before, f.targetId, f.reach))
    {
        walk = Walk{};
        walk.anchor = f.targetId;
        walk.reach = f.reach;
        walk.bestBeyond = beyond;
        walk.lastMs = f.nowMs;
    }
    else
    {
        walk = before;
        std::uint32_t const elapsed = f.nowMs - walk.lastMs;
        walk.lastMs = f.nowMs;
        bool clock = !f.casting;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        clock = clock || mutant == Mutant::WalkClockUnderHold;
#endif
        if (beyond <= walk.bestBeyond - SteeringRules::PROGRESS_YARDS)
        {
            walk.bestBeyond = beyond;
            walk.uncastMs = 0;
            walk.gaveUp = false;
        }
        else if (clock && !walk.gaveUp)
            walk.uncastMs += elapsed;
        bool ends = !walk.gaveUp && walk.uncastMs >= SteeringRules::NO_PROGRESS_MS;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        ends = ends && mutant != Mutant::WalkFirstForever;
#endif
        if (ends)
        {
            walk.gaveUp = true;
            r.walkGaveUp = true;
        }
    }
    r.walkFirst = !walk.gaveUp;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    r.walkFirst = r.walkFirst && mutant != Mutant::WalkFirstOff;
#endif
}

// VP2: whether the way comes into the keep-out of an area it does not start in. A way that meets none never breaks one
// by more than the slack
inline bool WayMeets(Area const* areas, std::size_t areaCount, Point const* way, std::size_t wayCount)
{
    using SteeringRules::Length;
    using SteeringRules::Sub;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::PathNeverWaits)
        return false;
#endif
    for (std::size_t a = 0; areas && wayCount > 1 && a < std::min(areaCount, AREAS_MAX); ++a)
    {
        Point const centre{areas[a].x, areas[a].y};
        float const keep = areas[a].radius + DANGER_MARGIN_YARDS - WAY_SLACK_YARDS;
        float const start = Length(Sub(way[0], centre));
        if (start < keep)
            continue;
        for (std::size_t p = 1; p < wayCount; ++p)
            if (SteeringRules::SegmentMin(Sub(way[p - 1], centre), Sub(way[p], centre)) < keep)
                return true;
    }
    return false;
}

// VP2: the areas hold the path up from now on; the clock keeps its start
inline void EdgeBegins(Edge& edge, std::uint32_t nowMs)
{
    if (edge.on)
        return;
    edge.on = true;
    edge.fromMs = nowMs;
}

// VP2: a path stands at the first point of `way`: whether the bot waits there for an area on it. The step asks it of
// the path that runs, the caller of one just ordered, before its first yard
inline bool PathWaits(Memory& m, Area const* areas, std::size_t areaCount, Point const* way, std::size_t wayCount,
                      Unit const* target, std::uint32_t nowMs)
{
    Edge& edge = m.edge;
    if (edge.crosses || !WayMeets(areas, areaCount, way, wayCount))
        return false;
    EdgeBegins(edge, nowMs);
    edge.waits = true;
    edge.wayCount = std::min(wayCount, WAY_MAX);
    std::copy_n(way, edge.wayCount, edge.way.begin());
    edge.targetKnown = target != nullptr;
    edge.target = target ? Point{target->x, target->y} : Point{};
    return true;
}

// VP2: whether a crossing goes on at this step; it ends once the bot was inside and is out, or at its bound. `keep`:
// the widest keep-out the bot stands in, 0 for none
inline bool Crosses(Facts const& f, Edge& edge, float keep)
{
    if (!edge.crosses)
        return false;
    if (keep <= 0.0f)
    {
        if (edge.inside)
            edge = Edge{};
        return edge.crosses;
    }
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (mutant == Mutant::CrossingTurnsBack)
    {
        edge = Edge{};
        return false;
    }
#endif
    if (!edge.inside)
    {
        edge.inside = true;
        edge.crossMs = f.nowMs;
    }
    float const throughMs = 2000.0f * keep / std::max(f.speed, 1.0f);
    if (static_cast<float>(f.nowMs - edge.crossMs) < throughMs + static_cast<float>(CROSS_SLACK_MS))
        return true;
    edge = Edge{};
    return false;
}

// VP2: the approach is a path: whether the areas near the bot go before it at this step (it leaves one, or waits)
inline bool EdgeHolds(Facts const& f, Unit const* target, float keep, Memory& m)
{
    Edge& edge = m.edge;
    bool const known = f.wayCount > 1;
    if (Crosses(f, edge, keep))
    {
        // A path that has met nothing over the horizon needs no crossing
        if (keep <= 0.0f && known &&
            static_cast<float>(f.nowMs - edge.crossMs) >= SteeringRules::HORIZON_SECONDS * 1000.0f &&
            !WayMeets(f.areas, f.areaCount, f.way.data(), f.wayCount))
            edge = Edge{};
        return false;
    }
    bool holds = keep > 0.0f;
    if (holds)
    {
        EdgeBegins(edge, f.nowMs);
        edge.waits = false;
    }
    else if (known)
    {
        holds = PathWaits(m, f.areas, f.areaCount, f.way.data(), f.wayCount, target, f.nowMs);
        if (!holds)
            edge = Edge{};
    }
    else if (edge.waits)
    {
        bool const moved =
            target && edge.targetKnown &&
            SteeringRules::Length(SteeringRules::Sub(Point{target->x, target->y}, edge.target)) > WAY_MOVED_YARDS;
        holds = !moved && WayMeets(f.areas, f.areaCount, edge.way.data(), edge.wayCount);
        edge.waits = holds;
    }
    bool over = holds && f.nowMs - edge.fromMs >= EDGE_WAIT_MS;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    over = over && mutant != Mutant::PathWaitsForever;
#endif
    if (!over)
        return holds;
    edge = Edge{};
    edge.crosses = true;
    edge.inside = keep > 0.0f;
    edge.crossMs = f.nowMs;
    return false;
}

// One step of Fight (FP1): its entries into `out`, or no order and why. `kept` is the memory the last step returned
inline Result Entries(Facts const& f, Memory const& kept, Entry* out, std::size_t outMax)
{
    using SteeringRules::Length;
    using SteeringRules::Sub;
    Result r;
    r.memory = kept;
    Memory& m = r.memory;
    if (!f.inFight || f.dead || f.flees || f.stays)
    {
        m = Memory{};
        return r;
    }
    if (m.targetId != f.targetId)
    {
#ifdef FIGHT_PLACE_RULES_MUTANTS
        std::uint64_t const first = m.targetId;
#endif
        // The next step still waits for a cast (AU60c)
        BackStep back = m.back;
        EndBack(back, f.nowMs);
        // The areas' clock and a crossing under way are the bot's (VP2); the way it waits before was the old target's
        Edge edge = m.edge;
        edge.waits = false;
        m = Memory{};
        m.targetId = f.targetId;
        m.back = back;
        m.edge = edge;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::RowOutlivesTarget && first)
            m.targetId = first;
#endif
    }
    // CF.122: the walk goes on only at a step that walks it (WalkStep); every other step ends it
    Walk const walked = m.walk;
    m.walk = Walk{};
    bool hides = f.standHolds;
    bool refusedHolds = !f.standHolds;
    bool stepsBack = !f.standHolds || f.standYields;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    hides = hides && mutant != Mutant::ReachWhileHidden;
    stepsBack = !hides || (f.standYields && mutant != Mutant::StepOutStaysStruck);
    refusedHolds = refusedHolds || mutant == Mutant::HoldsWhileHidden;
#endif
    if (hides)
    {
        // An edge and a lost sight before the hide are no longer the path's
        m.edge = Edge{};
        m.backsFrom = 0;
    }
    // FP3: with Fight the only source, a movement that is not the layer's own has the bot until it ended; FP4's path
    // is Fight's own order, so it waits too (CF13f)
    bool refuses = false;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    refuses = mutant == Mutant::RefusesForeign;
#endif
    if (!refuses && !f.otherSource && f.foreignMoves && (f.foreignEnds || f.foreignMs < ENDLESS_MOVE_MS))
    {
        r.why = Why::ForeignMove;
        // CF.114: other code's point move chose the bot's spot; the place row ends with its tries
        bool yields = f.foreignEnds && f.allowPlace;
#ifdef FIGHT_PLACE_RULES_MUTANTS
        yields = yields && mutant != Mutant::PlaceOutlivesForeign;
#endif
        if (yields)
        {
            r.placeYields = true;
            m.trying = false;
            m.failed = 0;
        }
        return r;
    }
    if (!refuses && !f.otherSource && f.sinceForeignStopMs < FOREIGN_STOP_MS)
    {
        r.why = Why::ForeignStop;
        return r;
    }
    if (f.cannotOrder)
    {
        r.why = Why::CannotOrder;
        return r;
    }
    Point const bot{f.x, f.y};
    Unit const* const target = Find(f, f.targetId);
    bool path = false;
    if (f.targetId)
    {
        // FP4: the far approach stays a path
        float const yards = target ? YardsTo(f, *target) : 0.0f;
        path = !hides && (f.rowPath || !target || yards > FAR_YARDS || !f.targetInSight || f.heightOutOfReach ||
                          f.straightHasNoFloor);
        r.inReach = target && !path && yards <= f.reach;
    }
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (path && mutant == Mutant::PathBeforeDanger)
    {
        r.why = Why::Path;
        return r;
    }
#endif

    // VP14a: FightBack knows no sight. Where the only place that sees the target lies in that enemy's reach, the bot
    // would step out of it and take the path back in for good: after one such step it stays and fights there
    if (path && !f.targetInSight && m.backsFrom)
    {
        if (f.nowMs - m.backsMs <= BACK_SIGHT_MS)
        {
            m.blindFrom = m.backsFrom;
            m.blindMs = f.nowMs;
        }
        m.backsFrom = 0;
    }
    bool blind = m.blindFrom && m.blindFrom == f.enemyId && f.nowMs - m.blindMs < BACK_BLIND_MS;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    blind = blind && mutant != Mutant::BackTurnsWithPath;
#endif

    // FightDanger: the DANGER_ROWS_MAX areas whose keep-out the bot stands in or could walk into over the horizon
    std::array<std::size_t, DANGER_ROWS_MAX> danger{};
    std::array<float, DANGER_ROWS_MAX> dangerEdge{};
    std::size_t dangerCount = 0;
    float standsIn = 0.0f;  // VP2: the widest keep-out the bot stands in
    float const walk = f.speed * SteeringRules::HORIZON_SECONDS;
    for (std::size_t a = 0; f.allowDanger && f.areas && a < std::min(f.areaCount, AREAS_MAX); ++a)
    {
        Area const& area = f.areas[a];
        float const edge = Length(Sub(bot, Point{area.x, area.y})) - area.radius - DANGER_MARGIN_YARDS;
        if (edge < -WAY_SLACK_YARDS)
            standsIn = std::max(standsIn, area.radius + DANGER_MARGIN_YARDS);
        if (edge > walk || (dangerCount == DANGER_ROWS_MAX && edge >= dangerEdge[DANGER_ROWS_MAX - 1]))
            continue;
        std::size_t at = std::min(dangerCount, DANGER_ROWS_MAX - 1);
        dangerCount = std::min(dangerCount + 1, DANGER_ROWS_MAX);
        for (; at > 0 && dangerEdge[at - 1] > edge; --at)
        {
            danger[at] = danger[at - 1];
            dangerEdge[at] = dangerEdge[at - 1];
        }
        danger[at] = a;
        dangerEdge[at] = edge;
    }

    // VP2: the areas go before a path; with none near nothing is kept of them
    if (!dangerCount)
        m.edge = Edge{};
    if (path)
    {
        r.pathYields = dangerCount && EdgeHolds(f, target, standsIn, m);
        r.crosses = m.edge.crosses;
        if (!r.pathYields)
        {
            r.why = Why::Path;
            return r;
        }
    }
    else
    {
        r.crosses = Crosses(f, m.edge, standsIn) && standsIn > 0.0f && target && f.allowReach && !r.inReach;
        if (r.inReach && standsIn <= 0.0f)
            m.edge = Edge{};
    }
    r.why = Why::Entries;
    bool const reachOn = target && f.allowReach && !path && !hides;
    // CF.122: beyond a melee reach under Fight's order the bot walks first
    bool melee = f.reachMelee;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    melee = melee || mutant == Mutant::WalkFirstAnyReach;
#endif
    if (reachOn && melee && !r.inReach)
        WalkStep(f, YardsTo(f, *target) - f.reach, walked, r);

    // The units with a layer default (KeepOutOf), nearest edge first: a creature in the fight is dropped, one not in
    // it stays unless FightKeepLow lifts it
    std::array<std::uint8_t, SteeringRules::UNITS_MAX> order{};
    std::array<Point, SteeringRules::UNITS_MAX> centre{};
    std::array<float, SteeringRules::UNITS_MAX> radius{};
    std::array<float, SteeringRules::UNITS_MAX> edge{};
    std::array<bool, SteeringRules::UNITS_MAX> ours{};
    std::array<bool, SteeringRules::UNITS_MAX> covers{};  // covers a sample still to be freed
    std::size_t keepOuts = 0;
    for (std::size_t u = 0; f.units && u < std::min(f.unitCount, SteeringRules::UNITS_MAX); ++u)
    {
        Unit const& unit = f.units[u];
        Point c;
        float range = 0.0f;
        if (!SteeringRules::KeepOutOf(unit, f.petYards, c, range))
            continue;
        float const e = Length(Sub(bot, c)) - range;
        std::size_t at = keepOuts++;
        for (; at > 0 && edge[at - 1] > e; --at)
        {
            order[at] = order[at - 1];
            centre[at] = centre[at - 1];
            radius[at] = radius[at - 1];
            edge[at] = edge[at - 1];
            ours[at] = ours[at - 1];
        }
        order[at] = static_cast<std::uint8_t>(u);
        centre[at] = c;
        radius[at] = range;
        edge[at] = e;
        ours[at] = (f.fightsUs && f.fightsUs[u]) || unit.id == f.targetId || unit.id == f.enemyId;
    }

    // The reach region: which samples the areas close, and the least damage a part of it takes
    std::uint8_t dangerRank = Steering::RankValue(Rank::FightDanger);
    std::size_t lift = 0;
    if (reachOn)
    {
        std::array<Point, REACH_SAMPLES> samples;
        ReachSamples(Point{target->x, target->y}, f.reach, samples);
        std::array<bool, REACH_SAMPLES> closed{};
        bool open = false;
        float leastDamage = std::numeric_limits<float>::max();
        for (std::size_t s = 0; s < REACH_SAMPLES; ++s)
        {
            float damage = 0.0f;
            for (std::size_t d = 0; d < dangerCount; ++d)
            {
                Area const& area = f.areas[danger[d]];
                float const yards = Length(Sub(samples[s], Point{area.x, area.y}));
                closed[s] = closed[s] || yards < area.radius + DANGER_MARGIN_YARDS;
                // The part of a near death's keep-out beyond its circle is no place to wait either
                bool const nearDeath = area.source == AreaSource::Death && area.damagePerSecond > 0.0f;
                damage += yards < area.radius + (nearDeath ? DANGER_MARGIN_YARDS : 0.0f) ? area.damagePerSecond : 0.0f;
            }
            open = open || !closed[s];
            leastDamage = std::min(leastDamage, damage);
        }
        r.covered = dangerCount > 0 && !open;
        if (r.covered)
        {
            r.liveSeconds = leastDamage > 0.0f ? f.health / leastDamage : std::numeric_limits<float>::max();
            r.stays = r.liveSeconds >= LIVE_SECONDS;
            if (r.stays)
            {
                dangerRank = Steering::RankValue(Rank::FightKeepLow);
                closed.fill(false);
            }
        }
        if (r.crosses)
        {
            dangerRank = Steering::RankValue(Rank::FightKeepLow);
            closed.fill(false);
        }
        // FightKeepLow: the fewest nearest keep-outs that must go below the reach for a sample of the region to be free
        // (the design's cover, I-FP2) and for one way towards it to be free. A way is what Decide can take: standing in
        // reach, or a direction whose whole horizon line comes PROGRESS_YARDS nearer the target, through no area that
        // keeps the bot out; a keep-out counts wherever the line meets it, since the layer measures a keep-out on the
        // whole move, whatever the stop. Per sample or way the farthest keep-out it meets in nearest-first order; the
        // least of these over the samples, and over the ways, is how many go; the larger of the two
        std::size_t needSamples = 0;
        std::size_t needWays = 0;
        bool anySample = false;
        bool anyWay = false;
        auto const way = [&](Point from, Point to, std::size_t& need, bool& any)
        {
            std::size_t last = 0;
            for (std::size_t k = 0; k < keepOuts; ++k)
            {
                if (ours[k] || SteeringRules::SegmentMin(Sub(from, centre[k]), Sub(to, centre[k])) >= radius[k])
                    continue;
                last = k + 1;
                covers[k] = true;
            }
            need = any ? std::min(need, last) : last;
            any = true;
        };
        Point const at{target->x, target->y};
        float const yards = Length(Sub(at, bot));
        bool const reaches = YardsTo(f, *target) <= f.reach;
        for (std::size_t c = 0; c <= SteeringRules::DIRECTIONS; ++c)
        {
            bool const stand = c == SteeringRules::DIRECTIONS;
            Point const end =
                stand ? bot : SteeringRules::Add(bot, SteeringRules::Scale(SteeringRules::Direction(c), walk));
            if (stand ? !reaches
                      : walk <= 0.0f || SteeringRules::SegmentMin(Sub(bot, at), Sub(end, at)) >
                                            yards - SteeringRules::PROGRESS_YARDS)
                continue;
            bool through = false;
            for (std::size_t d = 0; d < dangerCount && dangerRank == Steering::RankValue(Rank::FightDanger); ++d)
            {
                Area const& area = f.areas[danger[d]];
                Point const centreOf{area.x, area.y};
                float const keep = area.radius + DANGER_MARGIN_YARDS;
                through = through || (Length(Sub(bot, centreOf)) >= keep &&
                                      SteeringRules::SegmentMin(Sub(bot, centreOf), Sub(end, centreOf)) < keep);
            }
            if (!through)
                way(bot, end, needWays, anyWay);
        }
        for (std::size_t s = 0; s < REACH_SAMPLES; ++s)
            if (!closed[s])
                way(samples[s], samples[s], needSamples, anySample);
        lift = std::max(anySample ? needSamples : 0, anyWay ? needWays : 0);
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::KeepOutsAlone)
        {
            for (std::size_t k = 0; k < keepOuts; ++k)
            {
                bool alone = !ours[k];
                for (std::size_t s = 0; alone && s < REACH_SAMPLES; ++s)
                    alone = closed[s] || Length(Sub(samples[s], centre[k])) < radius[k];
                covers[k] = alone;
            }
            lift = keepOuts;
        }
#endif
    }

    // The rows, highest first, then one entry per unit, nearest first
    for (std::size_t d = 0; d < dangerCount; ++d)
    {
        Area const& area = f.areas[danger[d]];
        Entry entry = Row(Kind::FartherThan, Rank::FightDanger, area.radius + DANGER_MARGIN_YARDS);
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::FixedStep)
            entry.range = FIXED_STEP_YARDS;
#endif
        entry.rank = dangerRank;
        entry.x = area.x;
        entry.y = area.y;
        entry.z = area.z;
        entry.span = SteeringRules::Span::Space;
        Put(r, entry, out, outMax);
        ++r.dangerRows;
    }
    if (f.casting || (refusedHolds && f.sinceMoveRefusedMs < REFUSED_HOLD_MS && r.inReach))
    {
        Entry entry = Row(Kind::Within, Rank::FightHold, 0.0f);
#ifdef FIGHT_PLACE_RULES_MUTANTS
        if (mutant == Mutant::HoldBelowReach)
            entry.rank = Steering::RankValue(Rank::FightKeepLow);
#endif
        entry.x = f.x;
        entry.y = f.y;
        entry.z = f.z;
        entry.span = SteeringRules::Span::Space;
        Put(r, entry, out, outMax);
    }
    bool reachRow = reachOn;
    std::uint64_t reachId = f.targetId;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    reachRow = reachRow && !(mutant == Mutant::ReachOutOnly && r.inReach);
    reachId = mutant == Mutant::RowOutlivesTarget ? m.targetId : reachId;
#endif
    if (reachRow)
    {
        Entry entry = Row(Kind::Within, Rank::FightReach, f.reach);
        entry.anchor = Anchor::Unit;
        entry.unitId = reachId;
        entry.late = true;
        Put(r, entry, out, outMax);
    }
    bool const placeRole = f.role == Role::Melee || f.role == Role::Tank;
    if (target && !path && !hides && placeRole && f.allowPlace && f.placeWanted && PlaceOn(f, *target, m))
    {
        float apart = 0.0f, radius = 0.0f;
        PlaceDisc(f.reach, apart, radius);
        Entry entry = Row(Kind::Within, Rank::FightPlace, radius);
        if (f.role == Role::Tank)
        {
            float const angle = PlaceAngle(f, *target);
            entry.x = target->x + apart * std::cos(angle);
            entry.y = target->y + apart * std::sin(angle);
            entry.z = target->z;
            entry.span = SteeringRules::Span::Space;
        }
        else
        {
            entry.anchor = Anchor::Offset;
            entry.unitId = f.targetId;
            entry.x = -apart;
            entry.late = true;
        }
        Put(r, entry, out, outMax);
    }
    Unit const* const enemy = Find(f, f.enemyId);
    bool castGain = f.enemyCasts;
    bool distanceGain = f.needsDistance;
#ifdef FIGHT_PLACE_RULES_MUTANTS
    castGain = castGain && mutant != Mutant::BackIgnoresCast;
    distanceGain = distanceGain && mutant != Mutant::BackIgnoresDistance;
#endif
    bool backGains = enemy && !path && (!enemy->targetsBot || castGain || distanceGain);
#ifdef FIGHT_PLACE_RULES_MUTANTS
    backGains = backGains || (enemy && mutant == Mutant::BackWithoutGain);
#endif
    float stepYards = 0.0f;
    bool const backs = target && enemy && !placeRole && f.allowBack && !blind && !path;
    // VP17: a hide ends a step under way, the plain keep-out of the reach stays
    if (backs && stepsBack)
        stepYards = KeepBack(f, *target, *enemy, m.back);
    else
    {
        EndBack(m.back, f.nowMs);
        backGains = backGains && backs;
    }
    if (backGains || stepYards > 0.0f)
    {
        Entry entry = Row(Kind::FartherThan, Rank::FightBack, std::max(stepYards, f.enemyReach + BACK_MARGIN_YARDS));
        entry.anchor = Anchor::Unit;
        entry.unitId = f.enemyId;
        Put(r, entry, out, outMax);
        if (stepsBack && Length(Sub(Point{enemy->x, enemy->y}, bot)) + SteeringRules::KEPT_YARDS < entry.range)
        {
            m.backsFrom = f.enemyId;
            m.backsMs = f.nowMs;
        }
    }
    for (std::size_t k = 0; k < keepOuts; ++k)
    {
        bool const low = !ours[k] && k < lift && covers[k];
        if (!ours[k] && !low)
            continue;
        Entry entry =
            Row(ours[k] ? Kind::DefaultDrop : Kind::DefaultRank, low ? Rank::FightKeepLow : Rank::FightReach, 0.0f);
        entry.anchor = Anchor::Unit;
        entry.unitId = f.units[order[k]].id;
        Put(r, entry, out, outMax);
        r.lifted = static_cast<std::uint8_t>(r.lifted + (low ? 1 : 0));
    }
    return r;
}
}  // namespace FightPlaceRules

#endif
