/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STEERINGRULES_H
#define _PLAYERBOT_STEERINGRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string_view>
#include <type_traits>

#ifdef STEERING_RULES_MUTANTS
#include <chrono>
#endif

// The steering layer's rule (INTERFACE.md §2-§6, §9): one movement for the next moment from ranked range entries.
// Game-free, std only, fixed arrays, for the selftest (tests/steering-rules-selftest.cpp). It writes no row and issues
// no order; its caller acts. On land it is planar: height comes back from the ground only. Under water the same code
// decides in space, over places with a height (Point3): no other caller reaches a line of that form.
namespace SteeringRules
{
// Tuning values (INTERFACE.md §17)
constexpr std::size_t UNITS_MAX = 32;                      // the near picture's units
constexpr std::size_t LIST_MAX = 32;                       // the sources' entries
constexpr std::size_t ENTRIES_MAX = LIST_MAX + UNITS_MAX;  // with one default per unit
constexpr std::size_t RANKS_MAX = 24;                      // CF13b (FP5): 16 ranks, room for awareness-3's rows
constexpr std::size_t DIRECTIONS = 24;                     // the angles in the plane
constexpr std::size_t DIRECTIONS_IN_SPACE = 42;            // ... with 8 slants up, 8 down, straight up and down
// A candidate is an entry of a step's list of moves (Input::candidates of them), one per direction. The arrays
// have room for CANDIDATES_MAX; standing has the index after the last. The selftest builds it with a larger one too
#ifndef STEERING_CANDIDATES_MAX
#define STEERING_CANDIDATES_MAX 42
#endif
constexpr std::size_t CANDIDATES_MAX = STEERING_CANDIDATES_MAX;
constexpr std::size_t STANDING = CANDIDATES_MAX;
constexpr std::size_t CANDIDATES = CANDIDATES_MAX + 1;
static_assert(CANDIDATES_MAX >= DIRECTIONS_IN_SPACE, "every direction is a candidate, on land and in water");
constexpr std::size_t INTERVALS = 6;
constexpr float HORIZON_SECONDS = 3.0f;
constexpr float INTERVAL_SECONDS = HORIZON_SECONDS / INTERVALS;
constexpr float STEP_SECONDS = 0.2f;
constexpr float ORDER_SECONDS = 0.5f;  // the order's stretch: 3.5 yd on foot
constexpr float AGGRO_MARGIN_YARDS = 3.0f;
// A way under the walk (Entry::way). A step strays from its way by half of 15 degrees over an order's stretch; a point
// of the way counts as passed as near as WayRoundRules' SAME_PLACE_YARDS
constexpr float WAY_MARGIN_YARDS = 1.0f;  // the least margin where a way passes a circle nearer than the default
constexpr float WAY_STRAY_YARDS = 0.5f;
constexpr float WAY_PASSED_YARDS = 0.5f;
constexpr float WAY_AIM_YARDS = 0.25f;  // the entry's: with the same number the bot stands a hair before the point
// AT.5: a creature that cannot fly starts no fight past a height difference of 3 yd plus its combat distance, measured
// between the two bodies' edges (WorldObject::GetDistanceZ), so a unit's band holds both sizes too; a flyer's band
// and the default take every height
constexpr float NO_BAND_YARDS = 1.0e9f;
constexpr float NO_SHORE_YARDS = 1.0e9f;       // a unit that can follow the bot into the water and out of it
constexpr float SIGHT_LAPSE_SECONDS = 1.0f;    // a default keep-out lapses for sight only after this long out of sight
constexpr float THREAT_LAPSE_SECONDS = 20.0f;  // WP67a: ... and for a player, whom the bot remembers, after this long
constexpr float WAY_SIGHT_MOVE_YARDS = 1.0f;   // AT2a3: a way point nearer the bot's place than this is its place
constexpr std::uint32_t SIGHT_RECHECK_MS = 500;  // AT1b: the engine's sight of a unit answers the near fill this long
constexpr float RANK_TOLERANCE_YARDS = 0.25f;
constexpr float HOLD_YARDS = 1.0f;  // §6.5: how much worse the held last direction may be at a rank broken anyway
// The commitment (AV.13): a heading is kept this long against a turn of more than COMMIT_FREE_STEPS directions (30
// degrees), by the bot's skill (CommitMs); beyond 1.5 s the ranges break. It ends at once by what the heading meets
// within COMMIT_LOOK_SECONDS
constexpr std::uint32_t COMMIT_WORST_MS = 1200;
constexpr std::uint32_t COMMIT_BEST_MS = 500;
constexpr std::size_t COMMIT_FREE_STEPS = 2;
constexpr float COMMIT_LOOK_SECONDS = 0.6f;
constexpr float COMMIT_FREE_COS = 0.64278761f;  // in water a turn of more than 50 degrees waits: a slant is 45 off
constexpr float SURFACE_ROOM_YARDS = 0.1f;      // with less water above it no direction that rises takes a bot anywhere
constexpr float UNDER_YARDS = 1.0f;             // with more water above it a bot is the water rule's ...
constexpr float UNDER_STILL_YARDS = 0.5f;       // ... and stays so with more than this
constexpr float WISH_BELOW_YARDS = 2.0f;        // a wish this far under the ceiling takes a bot down
constexpr float KEPT_YARDS = 0.001f;            // a break this small is float noise: the entry is kept
constexpr float REACH_SLACK_YARDS = 0.01f;
constexpr float PROGRESS_YARDS = 0.5f;
constexpr std::uint32_t NO_PROGRESS_MS = 3000;
constexpr std::uint32_t LAPSE_CAP_MS = 5000;
// A fleeing bot (AS.39 to AS.41; INTERFACE.md §19.9)
constexpr std::size_t FLEE_INTERVALS = 2;  // its default keep-out is measured over the move's first second
constexpr float GAIN_TOLERANCE = 1e-3f;    // float noise: a direction gains on the filter when it leads away by more
constexpr float HOME_NEAR_YARDS = 0.1f;    // a chaser's home this near the bot gives the filter no direction
// A jump in the decision's place (jump-movement JM13; INTERFACE.md §6, point 7)
constexpr std::size_t JUMP_DIRECTIONS_MAX = 3;  // asked in a step, but by a flight without a way, which asks all
constexpr std::size_t JUMP_ARCS = 3;            // of one direction
constexpr float JUMP_BACK_YARDS = 2.0f;         // how far before a wall the last of them takes off
constexpr float JUMP_HIGHER_YARDS = 1.07f;      // a landing this much higher cannot be walked to from the lower one
constexpr float JUMP_COST_YARDS = 2.0f;         // what it must gain on a walk; twice that at the damage limit
constexpr float JUMP_RETURN_YARDS = 2.0f;       // a landing this near the last jump's place is a jump back ...
constexpr float JUMP_NEWS_YARDS = 1.0f;   // ... for which a break at one of the two places must have changed so far
constexpr float JUMP_FLED_YARDS = 1.0f;   // a cornered flight's next jump leads this much farther from its homes
constexpr float JUMP_FALL_SHARE = 0.15f;  // of the current health, where no entry states a limit
constexpr float JUMP_SECONDS_MAX = HORIZON_SECONDS;  // nothing is predicted beyond
static_assert(FLEE_INTERVALS >= 1 && FLEE_INTERVALS <= INTERVALS, "the look-ahead is part of the horizon");

constexpr float TWO_PI = 6.28318531f;
constexpr std::uint8_t NO_DIRECTION = 0xFF;
static_assert(CANDIDATES_MAX < 0xFE, "a candidate is held in a byte, beside NO_DIRECTION and NO_MOVE_YET");
constexpr std::int8_t NO_UNIT = -1;
constexpr std::uint8_t DEFAULT_SOURCE = 0xFF;  // the source value of the layer's own entries
constexpr std::uint8_t NO_RANK = 0xFF;

#ifdef STEERING_RULES_MUTANTS
// The selftest's wrong rules (INTERFACE.md §12), switched at run time; none of it exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    NoGround,
    RanksReversed,
    RanksSummed,
    LastOverStanding,
    TiesByOrder,
    VelocityFromPlaces,
    ChaserStraight,
    WaitsForAnyChaser,
    NoLapse,
    NoClock,
    LastWorld,
    GroundPerCandidate,
    ReadsTime,
    HoldAtKeptRank,
    StandingWinsTie,
    KeepOutAheadWithMargin,
    AwayAboveKeepOuts,
    FleesFromOldPlace,
    TrailBehind,
    WatchRefuses,
    WatchEndsAtStop,
    WatchLooksAtStop,
    WatchEndsInFight,
    WatchLooksInFight,
    StandUnwatched,     // AZ20b: a bot that only stands has no watch
    StandLooksOnOrder,  // ... it is looked at while it stands with its walk's order
    StandHoldsOrder,    // SteeringSourceRules.h: the stay of a bot that stood refuses its walk
    PostedLeads,        // LI27e: a bot posted in a dungeon is led off as one that only stands
    PostedNewOnly,      // ... and a creature it knows wakes it no more when it comes near
    StandLeavesAny,     // ThreatWalkRules.h: any creature that comes moves it (threat-walk's selftest)
    StandLeavesStill,   // ... also one that stood there before (threat-walk's selftest)
    StandEndsAtEdge,    // ... the stay ends at the edge of the creature's reach (threat-walk's selftest)
    StandForgets,       // ... the creature behind a hill comes no more (threat-walk's selftest)
    StandTrustsHeight,  // ... one above its band is no danger, though it comes down (threat-walk's selftest)
    AttentionNearOnly,
    AttentionStill,
    AttentionAnySide,
    WalkOffWay,
    WalkRoundsTarget,
    WalkUnknownTakes,
    RecoverCircle,
    ThreatAnyHeight,
    ThreatSightAtOnce,
    ThreatIgnoresSight,
    ThreatBandsFighter,
    SightAskedNearOnly,
    SightNeverSeenGraced,
    ThreatBandHere,
    SightAtPlaceAlone,
    BusyKeepsHome,
    WalkOpensUnseen,
    WalkChosenUnbound,
    UnheardHeld,
    HeardForgotten,
    UnreadHeld,
    TurnTakesNew,
    RepeatsAtOnce,
    RepeatIsAnyEnd,
    RepeatIsAnyCreature,
    WalkDoorForHeld,
    WalkOrderEndOnly,
    WalkGoalOpens,
    WalkGoalNoLapse,
    FightRefuses,
    WayKeepOutsWhole,
    WayMoveWhole,
    WayMarginDefault,
    WayMarginAny,
    WayMarginExact,
    WayForgetsHidden,
    WayAimPassed,
    CommitNoEnd,
    CommitIntoWall,
    CommitIntoDanger,
    CommitIntoFresh,
    CommitOverStanding,
    CommitInFlight,
    CommitSkillSwapped,
    FleeIntoWall,
    OrderRefused,    // SteeringSourceRules.h: a hide refuses an order
    OrderIsNoWalk,   // SteeringSourceRules.h: only Raw::Move counts as a walk
    HideUnderReach,  // the rank table: StandHide and FightReach swapped (the selftest's)
    NoCloseWay,
    CloseWayFirst,
    GroundAskedOnce,      // GroundAgain: a walk that goes nowhere is not asked again
    GroundNotWalkedBack,  // GroundAgain: an answer from beyond a real edge counts
    ThreatLetGo,          // ThreatWalkRules.h: a player out of the look is gone at once (walk-choice's selftest)
    EveryEntryLate,       // VP28: a keep-out has the chased unit late as well
    CurveUnasked,         // CurveKeeps (turn-curve's selftest): every curve passes
    CurveAnchorsStand,    // ... the anchors do not move meanwhile
    CurveNeverInside,     // ... a curve in a circle the straight order is in as deep is refused
    // The jumps (jump-movement's designs/jump-in-the-rule.md, §5), asked by STEERING_JUMP_WRONG
    JumpUnasked,
    JumpForgetsWalk,
    JumpForLooks,
    JumpIsWalk,
    JumpPullsUnsaid,
    JumpAsksAll,
    NoWayUnasked,
    JumpFirstSecond,
    JumpFirstAsked,
    JumpClipsCaster,
    JumpAgainstFilter,
    JumpSeesTrail,
    JumpStopped,
    JumpBreaksHeading,
    JumpKeepsHeading,
    JumpOpensWay,
    JumpAnywhere,
    JumpNoPrice,
    JumpPassingBy,
    JumpFreeWay,
    JumpBlindBelow,
    JumpIntoPit,
    JumpAnyDamage,
    JumpLate,
    JumpIntoTrench,
    JumpStandCharged,
    JumpTolerant,
    JumpLeapsAgain,
    JumpGoesBack,
    JumpFleesOnSpot,
    // The rule in water (water-movement's designs/steering-3d.md, §7), asked by STEERING_WATER_WRONG
    WaterUnclamped,
    WaterBandHere,
    WaterWishFlickers,
    WaterPitchLost,
    WaterChaserLevel,
    WaterReportFlat,
    WaterFilterInSpace,
    WaterLevelNeutral,
    WaterOnLand,
    WaterCommitLand,
    WaterFlat,
    WaterThroughSurface,
    WaterHoldsUp,
    WaterLastKept,
    WaterHoldLand,
    WaterBandEntry,
    // Who can follow (WM13)
    ShoreIgnored,
    ShoreStopsSwimmer,
    ShoreReachKept,
    // The bot that goes to and fro (AZ15)
    SwingsOn,
    SwingRestsAtOnce,
    SwingRestsInKeepOut
};

inline Mutant mutant = Mutant::None;
#define STEERING_JUMP_WRONG(name) (mutant == Mutant::name)
#define STEERING_WATER_WRONG(name) (mutant == Mutant::name)
#else
#define STEERING_JUMP_WRONG(name) false
#define STEERING_WATER_WRONG(name) false
#endif

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
};

inline Point Add(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
inline Point Sub(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
inline Point Scale(Point a, float factor) { return {a.x * factor, a.y * factor}; }
inline float Dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
inline float Length(Point a) { return std::sqrt(Dot(a, a)); }

// A place in water. No constructor of two numbers: a pair in braces stays a Point
struct Point3
{
    constexpr Point3() = default;
    constexpr Point3(float placeX, float placeY, float placeZ) : x(placeX), y(placeY), z(placeZ) {}

    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Point3 Add(Point3 const& a, Point3 const& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Point3 Sub(Point3 const& a, Point3 const& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Point3 Scale(Point3 const& a, float factor) { return {a.x * factor, a.y * factor, a.z * factor}; }
inline float Dot(Point3 const& a, Point3 const& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(Point3 const& a) { return std::sqrt(Dot(a, a)); }

// The rule's code is one for both types of place P: Point on land, Point3 in water
template <typename P>
inline constexpr bool IN_SPACE = std::is_same_v<P, Point3>;

template <typename P>
P PlaceAt(float x, float y, [[maybe_unused]] float z)
{
    if constexpr (IN_SPACE<P>)
        return {x, y, z};
    else
        return {x, y};
}

// A place or a way as the map shows it
inline Point Level(Point a) { return a; }
inline Point Level(Point3 const& a) { return {a.x, a.y}; }

// The candidate directions, 15 degrees apart from the map's x axis towards y: a table, not a cosine per step
constexpr std::array<float, 7> COS_15{1.0f, 0.96592583f, 0.8660254f, 0.70710678f, 0.5f, 0.25881905f, 0.0f};
static_assert(DIRECTIONS == 24, "the direction table holds 24 directions");

constexpr float DirectionCos(std::size_t k)
{
    k %= DIRECTIONS;
    if (k <= 6)
        return COS_15[k];
    if (k <= 12)
        return -COS_15[12 - k];
    if (k <= 18)
        return -COS_15[k - 12];
    return COS_15[24 - k];
}

inline Point Direction(std::size_t direction)
{
    if (direction >= DIRECTIONS)
        return {};
    return {DirectionCos(direction), DirectionCos(direction + 18)};
}

// The directions in water: 0 to 23 level, as on land; 24 to 31 up and 32 to 39 down at 45 degrees, over the bearings of
// every third level one; 40 straight up, 41 straight down
constexpr std::size_t SLANTS_DOWN = 32;
constexpr std::size_t STRAIGHT_UP = 40;
constexpr std::array<Point3, DIRECTIONS_IN_SPACE> SPACE_DIRECTIONS = []
{
    constexpr float SLANT = 0.70710678f;
    std::array<Point3, DIRECTIONS_IN_SPACE> all{};
    for (std::size_t k = 0; k < DIRECTIONS; ++k)
        all[k] = {DirectionCos(k), DirectionCos(k + 18), 0.0f};
    for (std::size_t k = 0; k < 8; ++k)
    {
        Point3 const level = all[3 * k];
        all[DIRECTIONS + k] = {level.x * SLANT, level.y * SLANT, SLANT};
        all[SLANTS_DOWN + k] = {level.x * SLANT, level.y * SLANT, -SLANT};
    }
    all[STRAIGHT_UP] = {0.0f, 0.0f, 1.0f};
    all[STRAIGHT_UP + 1] = {0.0f, 0.0f, -1.0f};
    return all;
}();

inline float DirectionAngle(std::size_t direction) { return static_cast<float>(direction) * (TWO_PI / DIRECTIONS); }

inline std::size_t NearestDirection(float angle)
{
    return static_cast<std::size_t>(std::lround(angle / (TWO_PI / DIRECTIONS))) % DIRECTIONS;
}

// The direction a candidate moves along: on land its own index; standing has none (Direction gives no way for it)
inline std::size_t DirectionOf(std::size_t candidate) { return candidate; }

inline float AngleOf(std::size_t candidate) { return DirectionAngle(DirectionOf(candidate)); }

// The way of one yard along a candidate; standing has none
template <typename P>
P DirectionIn(std::size_t candidate)
{
    if constexpr (IN_SPACE<P>)
        return candidate < DIRECTIONS_IN_SPACE ? SPACE_DIRECTIONS[candidate] : Point3{};
    else
    {
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::WaterOnLand && candidate >= DIRECTIONS && candidate < DIRECTIONS_IN_SPACE)
            return Level(SPACE_DIRECTIONS[candidate]);
#endif
        return Direction(DirectionOf(candidate));
    }
}

// The direction in water a way leads along the most; of equal ones the lowest number
inline std::size_t NearestInSpace(Point3 const& way)
{
    std::size_t best = 0;
    for (std::size_t c = 1; c < DIRECTIONS_IN_SPACE; ++c)
        if (Dot(way, SPACE_DIRECTIONS[c]) > Dot(way, SPACE_DIRECTIONS[best]))
            best = c;
    return best;
}

// A set of directions, or of candidates
class DirectionSet
{
public:
    void Add(std::size_t k) { words[k / 32] |= 1u << (k % 32); }
    bool Has(std::size_t k) const { return words[k / 32] & (1u << (k % 32)); }
    bool Any() const
    {
        return std::any_of(words.begin(), words.end(), [](std::uint32_t word) { return word != 0; });
    }
    DirectionSet Without(DirectionSet const& other) const
    {
        DirectionSet left = *this;
        for (std::size_t i = 0; i < words.size(); ++i)
            left.words[i] &= ~other.words[i];
        return left;
    }
    bool operator==(DirectionSet const&) const = default;

private:
    std::array<std::uint32_t, (CANDIDATES_MAX + 31) / 32> words{};
};

enum class Side : std::uint8_t
{
    Enemy,
    Ally
};

enum class UnitState : std::uint8_t
{
    Free,
    FightsBot,
    FightsOther,
    RunsHome
};

// One unit of the near picture (§3): a place and a velocity at its allowed speed, nothing more
struct Unit
{
    std::uint64_t id = 0;
    Side side = Side::Enemy;
    // World PvP WP66: a player. With a reach it is an enemy the bot keeps away from (WP67a): never busy, never taken on
    // the way, and it moves on
    bool player = false;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool moving = false;
    float moveAngle = 0.0f;     // the direction of the server's current move (a player's: keys and facing)
    float allowedSpeed = 0.0f;  // the speed it moves with now, its effects counted (AllowedSpeed); 0 if it cannot move
    bool targetsBot = false;    // fill for enemies only: it may be chasing the bot (AnchorChases)
    UnitState state = UnitState::Free;
    float aggroReach = 0.0f;  // against this bot's level; 0 if it would not attack on sight
    float closesTo = 0.0f;    // how near its chase comes to the bot: the engine's melee chase ends at both hitboxes
    bool attacksFromRange = false;
    float homeX = 0.0f;  // where it runs home to: a patrol's reset point, else its home position (§4)
    float homeY = 0.0f;
    float facing = 0.0f;
    // AT1a (AT.5): the height difference between the bot and its keep-out's anchor (its place, its home while it runs
    // home or fights someone else), never negative, the smallest over the bot's place and its way within the
    // keep-out's radius (HeightToWay, AT2a3); the band the engine allows it, the bot's sight of it now, and how long it
    // has been out of that sight. The defaults take every height and sight
    float heightToBot = 0.0f;
    float bandYards = NO_BAND_YARDS;
    bool inSight = true;
    float unseenSeconds = 0.0f;
    float movePitch = 0.0f;  // in water: how far above level its move leads, beside moveAngle
    // WM13: how far towards the bot it can come where the bot's place is closed to it (ShoreYards)
    float shoreYards = NO_SHORE_YARDS;
#ifdef STEERING_RULES_MUTANTS
    float lastX = 0.0f;
    float lastY = 0.0f;
#endif
};

// A creature that targets or fights the bot: the fight has begun, and the fight's rules own it (AS.32)
inline bool Fights(Unit const& unit) { return unit.targetsBot || unit.state == UnitState::FightsBot; }

// The shore's search: the looks along the line, then the halvings of the piece it lies in
constexpr std::size_t SHORE_LOOKS = 8;
constexpr std::size_t SHORE_HALVINGS = 3;

// WM13: how far from a unit towards the bot, `yards` off, the ground it can be on ends. The engine lets a creature
// attack a bot in water only when it can enter water, and one on dry land only when it can leave it (Unit::
// isInAccessiblePlaceFor); `enters` and `leaves` say so. NO_SHORE_YARDS where the bot's place is open to it: nothing is
// read then. wetAt(share): whether there is water at that share of the line, from the unit (0) to the bot (1). The
// shore is the one nearest the bot, taken up to a piece of the last halving too near it, never too far; 0: none found
template <typename WetAt>
float ShoreYards(bool enters, bool leaves, bool botWet, float yards, WetAt&& wetAt)
{
    if ((botWet ? enters : leaves) && !STEERING_WATER_WRONG(ShoreStopsSwimmer))
        return NO_SHORE_YARDS;
    float closed = 1.0f;
    for (std::size_t i = SHORE_LOOKS; i-- > 0;)
    {
        float open = static_cast<float>(i) / static_cast<float>(SHORE_LOOKS);
        if (wetAt(open) == botWet)
        {
            closed = open;
            continue;
        }
        for (std::size_t k = 0; k < SHORE_HALVINGS; ++k)
        {
            float const middle = (open + closed) / 2.0f;
            (wetAt(middle) == botWet ? closed : open) = middle;
        }
        return closed * yards;
    }
    return 0.0f;
}

// WM13: a unit whose ground ends at `shoreYards`: its chase ends there (UnitTrack) and so does its reach, on which the
// margin of a keep-out comes, so a bot stays out of water or off a bank within the reach. One that does not chase stays
// where it is for the forecast: its reach was cut from there
inline void EndAtShore(Unit& unit, float shoreYards)
{
    if (shoreYards >= NO_SHORE_YARDS)
        return;
    unit.shoreYards = shoreYards;
    if (!STEERING_WATER_WRONG(ShoreReachKept))
        unit.aggroReach = std::min(unit.aggroReach, shoreYards);
    if (unit.targetsBot)
        return;
    unit.moving = false;
    unit.movePitch = 0.0f;
}

// WP67a: a player the bot keeps away from; no other player has a reach
inline bool IsThreat(Unit const& unit) { return unit.player && unit.aggroReach > 0.0f; }

// How long out of sight a unit's keep-out lasts. A player behind a tree is not forgotten at once: a way round it leads
// out of its sight, and back
inline float LapseSeconds(Unit const& unit) { return IsThreat(unit) ? THREAT_LAPSE_SECONDS : SIGHT_LAPSE_SECONDS; }

// AT.5: whether the engine could let a creature start on the bot from where its keep-out stands: inside its height
// band, and in sight or out of it for less than SIGHT_LAPSE_SECONDS, so a keep-out does not flicker at a corner. Its
// range is the keep-out's own disc
inline bool InBandAndSight(Unit const& unit)
{
#ifdef STEERING_RULES_MUTANTS
    bool const band = mutant == Mutant::ThreatAnyHeight || unit.heightToBot <= unit.bandYards;
    if (mutant == Mutant::ThreatIgnoresSight)
        return band;
    if (mutant == Mutant::ThreatSightAtOnce)
        return band && unit.inSight;
    return band && (unit.inSight || unit.unseenSeconds < LapseSeconds(unit));
#else
    return unit.heightToBot <= unit.bandYards && (unit.inSight || unit.unseenSeconds < LapseSeconds(unit));
#endif
}

// AT2a3 (AT.5): the engine tests a creature's band when its range passes, at the height the bot has then. So the
// height a keep-out is measured by is the smallest difference between its anchor's height and the bot's, at the bot's
// place (way[0]) and along its way where the way runs within `radius` of the anchor, the way's height linear between
// its points: a creature up the slope the bot walks is in its band before the bot leaves the dip below it
inline float HeightToWay(Point anchor, float anchorZ, float radius, Point const* way, float const* wayZ,
                         std::size_t count)
{
    if (!count)
        return 0.0f;
    float best = std::fabs(anchorZ - wayZ[0]);
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::ThreatBandHere)
        return best;
#endif
    for (std::size_t i = 1; i < count && best > 0.0f; ++i)
    {
        // The piece's share within the radius: |from + t along| <= radius for t in [enter, leave] of [0, 1]
        Point const along = Sub(way[i], way[i - 1]);
        Point const from = Sub(way[i - 1], anchor);
        float const a = Dot(along, along);
        float const b = Dot(from, along);
        float const c = Dot(from, from) - radius * radius;
        float enter = 0.0f;
        float leave = 1.0f;
        if (a > 0.0f)
        {
            float const discriminant = b * b - a * c;
            if (discriminant < 0.0f)
                continue;
            float const root = std::sqrt(discriminant);
            enter = std::max(0.0f, (-b - root) / a);
            leave = std::min(1.0f, (-b + root) / a);
            if (enter > leave)
                continue;
        }
        else if (c > 0.0f)
            continue;
        float const z0 = wayZ[i - 1] + enter * (wayZ[i] - wayZ[i - 1]);
        float const z1 = wayZ[i - 1] + leave * (wayZ[i] - wayZ[i - 1]);
        float const low = std::min(z0, z1);
        float const high = std::max(z0, z1);
        best = std::min(best, anchorZ < low ? low - anchorZ : anchorZ > high ? anchorZ - high : 0.0f);
    }
    return best;
}

enum class Anchor : std::uint8_t
{
    Unit,
    Point,
    Offset  // a point offset from a unit by its facing; it moves with the unit
};

// DefaultRank and DefaultDrop are a source's override of the layer's default for the unit it names (§4), and so is
// DefaultMargin: its range replaces AGGRO_MARGIN_YARDS there (the walk's, where its way passes nearer), and the default
// stands also while the unit is out of the bot's sight (AV.24: the walk knows it). AwayFrom states that the bot flees
// (AS.39 to AS.41, §19.9): its point is the home of a creature that fights the bot, its unit an enemy player to get
// away from (world PvP WP63); it has no range and measures nothing
enum class Kind : std::uint8_t
{
    FartherThan,
    Within,
    DefaultRank,
    DefaultDrop,
    AwayFrom,
    DefaultMargin
};

// In water: what a point's entry measures. An entry on a unit is always in space, for a unit has its height
enum class Span : std::uint8_t
{
    Map,    // the point is a post through all heights: its source gave none
    Space,  // the point
    Height  // a level, z alone: only for a within that is not close
};

// One ranked range requirement (§4)
struct Entry
{
    Anchor anchor = Anchor::Point;
    std::uint64_t unitId = 0;
    float x = 0.0f;  // Point: the place; Offset: yards ahead of the unit by its facing
    float y = 0.0f;  // Point: the place; Offset: yards to its left
    Kind kind = Kind::Within;
    float range = 0.0f;
    std::uint8_t rank = 0;  // a value of Steering::Rank; 0 is the highest
    std::uint8_t source = 0;
    std::uint8_t intervals = INTERVALS;  // a farther than is measured over the move's first intervals (AS.41)
    bool whole = false;                  // a farther than entered at all counts as its whole range (a caster, AS.41)
    // A within of a way's next point: the pieces of the way are proven, not what lies beside them or behind the point.
    // So a move ends at the point at the latest, and every keep-out is judged only as far as the move goes
    bool way = false;
    // A within of a point the bot walks straight up to (VP14a, CloseWay). Without it the bot rests up to 1.9 yd from
    // any point, whatever the range: every other order is ORDER_SECONDS long, in one of the DIRECTIONS
    bool close = false;
    // VP28: an entry on the unit the bot chases takes it from Input::chased, where the bot saw it a moment ago
    bool late = false;
    std::uint32_t endsAtMs = 0;
    // How much of the current health a jump's landing may cost for the source's sake, as a share; negative: not stated
    float fall = -1.0f;
    // Read in water alone
    float z = 0.0f;  // Point: the place's height, where the span takes it
    Span span = Span::Map;
    float band = NO_BAND_YARDS;  // a farther than is broken only within this height difference too
};

// The layer's list: the sources' entries, each with its lapse
struct List
{
    std::array<Entry, LIST_MAX> entries{};
    std::size_t count = 0;
};

// Whether a time has come, across the wrap of a 32-bit millisecond clock
inline bool Ended(std::uint32_t endsAtMs, std::uint32_t nowMs)
{
    return static_cast<std::int32_t>(endsAtMs - nowMs) <= 0;
}

inline void Clear(List& list, std::uint8_t source)
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.entries[i].source != source)
            list.entries[kept++] = list.entries[i];
    list.count = kept;
}

// Replaces the source's entries; each ends lapseMs from now, capped. False when the list had no room for all
inline bool Replace(List& list, std::uint8_t source, Entry const* entries, std::size_t count, std::uint32_t nowMs,
                    std::uint32_t lapseMs)
{
    Clear(list, source);
    std::uint32_t const endsAt = nowMs + std::min(lapseMs, LAPSE_CAP_MS);
    for (std::size_t i = 0; i < count; ++i)
    {
        if (list.count == LIST_MAX)
            return false;
        Entry& entry = list.entries[list.count++];
        entry = entries[i];
        entry.source = source;
        entry.endsAtMs = endsAt;
    }
    return true;
}

// Every entry not renewed ends by itself
inline void Lapse(List& list, std::uint32_t nowMs)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::NoLapse)
        return;
#endif
    std::size_t kept = 0;
    for (std::size_t i = 0; i < list.count; ++i)
        if (!Ended(list.entries[i].endsAtMs, nowMs))
            list.entries[kept++] = list.entries[i];
    list.count = kept;
}

// Death, a teleport and a change of map empty the list (§10)
inline void Empty(List& list) { list.count = 0; }

inline bool Active(List const& list) { return list.count > 0; }

// Whether this source has entries in the list
inline bool Holds(List const& list, std::uint8_t source)
{
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.entries[i].source == source)
            return true;
    return false;
}

// Whether every entry of the list is of a source in the mask, a bit per source (true for an empty list)
inline bool OnlySources(List const& list, std::uint32_t sources)
{
    for (std::size_t i = 0; i < list.count; ++i)
        if (!(sources & 1u << list.entries[i].source))
            return false;
    return true;
}

// Invariant 5: a velocity is the direction of the current move at the allowed speed, never measured
inline Point Velocity(Unit const& unit)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::VelocityFromPlaces)
        return {(unit.x - unit.lastX) / STEP_SECONDS, (unit.y - unit.lastY) / STEP_SECONDS};
#endif
    if (!unit.moving || unit.allowedSpeed <= 0.0f)
        return {};
    return {std::cos(unit.moveAngle) * unit.allowedSpeed, std::sin(unit.moveAngle) * unit.allowedSpeed};
}

template <typename P>
P VelocityIn(Unit const& unit)
{
    Point const level = Velocity(unit);
    if constexpr (IN_SPACE<P>)
    {
        if (!unit.moving || unit.allowedSpeed <= 0.0f)
            return {};
        float const share = STEERING_WATER_WRONG(WaterPitchLost) ? 1.0f : std::cos(unit.movePitch);
        return {level.x * share, level.y * share, std::sin(unit.movePitch) * unit.allowedSpeed};
    }
    else
        return level;
}

// The engine's speeds of a unit as it moves now (§3), the effects on it counted
struct SpeedOf
{
    bool canMove = false;
    bool onSpline = false;     // a server spline runs (a creature's or a bot's move; a client's player has none)
    float splineSpeed = 0.0f;  // that spline's own speed: walk or run as the move was launched, or a set speed
    bool walkFlag = false;
    float walk = 0.0f;
    float top = 0.0f;  // run, or the faster of run and flight while it flies
};

// A unit's allowed speed (§3): a running spline's own speed (a walking spline sets no walk flag on the unit), never
// above the unit's top speed, so a charge, jump, knockback or flight path is not carried forward at its brief speed
// (the next step sees the new place); off a spline, walk with the walk flag, else the top speed. 0 if it cannot move
inline float AllowedSpeed(SpeedOf const& in)
{
    if (!in.canMove)
        return 0.0f;
    if (in.onSpline && in.splineSpeed > 0.0f)
        return std::min(in.splineSpeed, in.top);
    return in.walkFlag ? std::min(in.walk, in.top) : in.top;
}

// The layer's own keep-outs (§4): for every enemy with an aggro reach that does not target the bot and that the engine
// could let start on it (InBandAndSight, AT.5), farther than the reach plus the margin, plus the distance the bot's
// pet follows at while it has one out (AS.24: a creature that takes the pet takes the bot into the fight), at its
// place. Only a free creature has one (AT60, §3.13 rule 1): one that fights someone else or runs home starts no fight
// (CreatureAI::MoveInLineOfSight returns while it is engaged), and keeps no disc at its home. A source overrides it for
// a unit it names: DefaultRank gives it that rank (the highest of several), DefaultDrop drops it unless another source
// re-ranks it, DefaultMargin gives it another margin (the least of several). For a fleeing bot (AS.41): the reach
// without the margin, the pet's distance kept, measured over the move's first second; a creature marked as casting
// counts as entered to its centre.
// In water (`swims`) the bot's own step changes its height, so no band leaves a creature out here: the entry carries it
inline std::size_t AddDefaults(Unit const* units, std::size_t unitCount, Entry const* list, std::size_t listCount,
                               std::uint8_t defaultRank, float petYards, bool flees, Entry* out, std::size_t outMax,
                               bool swims = false)
{
#ifdef STEERING_RULES_MUTANTS
    flees = flees && mutant != Mutant::KeepOutAheadWithMargin;
#endif
    std::size_t added = 0;
    for (std::size_t u = 0; u < unitCount && added < outMax; ++u)
    {
        Unit const& unit = units[u];
        if (unit.side != Side::Enemy || unit.aggroReach <= 0.0f || Fights(unit))
            continue;
        bool const threat = swims ? unit.inSight || unit.unseenSeconds < LapseSeconds(unit) : InBandAndSight(unit);
        if ((!swims && !threat && unit.heightToBot > unit.bandYards) ||
            (swims && STEERING_WATER_WRONG(WaterBandHere) && unit.heightToBot > unit.bandYards))
            continue;
#ifdef STEERING_RULES_MUTANTS
        bool const busyKept = mutant == Mutant::BusyKeepsHome;
#else
        bool constexpr busyKept = false;
#endif
        if (unit.state != UnitState::Free && !unit.player && !busyKept)
            continue;
        bool dropped = false;
        bool reranked = false;
        bool known = threat;
        std::uint8_t rank = defaultRank;
        float margin = AGGRO_MARGIN_YARDS;
        for (std::size_t i = 0; i < listCount; ++i)
        {
            Entry const& entry = list[i];
            if (entry.anchor != Anchor::Unit || entry.unitId != unit.id)
                continue;
            if (entry.kind == Kind::DefaultRank)
            {
                rank = reranked ? std::min(rank, entry.rank) : entry.rank;
                reranked = true;
            }
            else if (entry.kind == Kind::DefaultDrop)
                dropped = true;
            else if (entry.kind == Kind::DefaultMargin)
            {
#ifdef STEERING_RULES_MUTANTS
                if (mutant == Mutant::WayMarginDefault)
                    continue;
                if (mutant == Mutant::WayMarginAny)
                    margin = entry.range;
#endif
                margin = std::min(margin, std::max(entry.range, WAY_MARGIN_YARDS));
                known = true;
#ifdef STEERING_RULES_MUTANTS
                known = threat || mutant != Mutant::WayForgetsHidden;
#endif
            }
        }
        if (!known || (dropped && !reranked))
            continue;
        Entry& made = out[added++];
        made = Entry{};
        made.kind = Kind::FartherThan;
        made.range = unit.aggroReach + (flees ? 0.0f : margin) + std::max(0.0f, petYards);
        made.rank = rank;
        made.source = DEFAULT_SOURCE;
        if (flees)
        {
            made.intervals = FLEE_INTERVALS;
            made.whole = unit.attacksFromRange;
        }
        made.anchor = Anchor::Unit;
        made.unitId = unit.id;
        if (swims && !STEERING_WATER_WRONG(WaterBandHere))
            made.band = unit.bandYards;
#ifdef STEERING_RULES_MUTANTS
        if (unit.state != UnitState::Free)
        {
            made.anchor = Anchor::Point;
            made.x = unit.homeX;
            made.y = unit.homeY;
        }
#endif
    }
    return added;
}

struct Bot
{
    float x = 0.0f;
    float y = 0.0f;
    float facing = 0.0f;
    float speed = 0.0f;  // its allowed speed now: a bot runs or stands
    bool canMove = true;
    // A spell's movement carries it (the engine's controlled slot: a charge, jump, knockback, fear; AT.8): no order and
    // no stop until it lands
    bool carried = false;
    float petYards = 0.0f;  // the distance its pet follows it at, the pet's reach included; 0 without a pet out
    float z = 0.0f;         // on land for the keep-outs of a jump alone, beside the units' heights
};

using RankBreaks = std::array<float, RANKS_MAX>;

// The last jump of a bot that does not flee: its two places, and what standing at each broke then
struct LastJump
{
    bool known = false;
    Point from;
    Point to;
    RankBreaks atFrom{};
    RankBreaks atTo{};
};

// Where a flight's jumps have brought it farthest from its homes, and how far that was, summed over them
struct Fled
{
    bool known = false;
    Point at;
    float homes = 0.0f;
};

// The last turn that was not the way back of the one before it. A bot that makes it again at the same place goes to and
// fro and gains nothing
struct Swing
{
    std::uint8_t from = NO_DIRECTION;
    std::uint8_t to = NO_DIRECTION;
    bool again = false;  // the bot made it again, or stands for it
    Point3 at;           // where it was made; of a bot that stands, its place
};

// What the rule keeps between steps; the caller hands it back in
struct Memory
{
    bool started = false;
    std::uint8_t lastDirection = NO_DIRECTION;  // the candidate last ordered
    bool broken = false;  // the no-progress clock: the highest broken rank, its depth, when it last improved
    std::uint8_t worstRank = 0;
    float refDepth = 0.0f;
    std::uint32_t improvedAtMs = 0;
    std::uint32_t pushedAtMs = 0;  // the last step a keep-out narrowed the choice (the report's quiet)
    std::uint32_t headedAtMs = 0;  // since when the heading is kept: a start, or the last turn beyond the free one
    bool leapt = false;            // this flight has had its one jump that does not gain on the filter
    LastJump jumped;
    Fled fled;
    Swing swing;
    bool water = false;  // the water rule decided the last step
};

// Where the caller lets a decision be a jump
enum class Jumps : std::uint8_t
{
    Never,
    NoWay,  // only a flight whose every direction the ground refused
    Any
};

struct Input
{
    Bot bot;
    Unit const* units = nullptr;
    std::size_t unitCount = 0;
    Unit const* chased = nullptr;    // VP28: one of the units as a late entry has it; every other entry has it as it is
    Entry const* entries = nullptr;  // the list, lapsed by the caller
    std::size_t entryCount = 0;
    std::uint8_t defaultRank = 0;         // set it to Steering::Rank::DefaultKeepOut: 0 is the top rank
    std::uint8_t dangerRank = NO_RANK;    // Steering::Rank::FightDanger: harmful ground ends a commitment
    std::uint32_t commitMs = 0;           // how long a heading is kept (CommitMs); 0: no commitment
    std::size_t candidates = DIRECTIONS;  // the moves to choose from, beside standing; the water form sets its own
    Memory memory;
    std::uint32_t nowMs = 0;
    Jumps jumps = Jumps::Never;
    // In water: the height the bot floats at with its head out. It gets no higher, and one found higher is taken there
    float ceiling = std::numeric_limits<float>::max();
};

// Whether something draws the bot down: a within whose place is known to lie more than WISH_BELOW_YARDS under the
// ceiling, or a corner of a dive at any depth, for a tunnel's lip may hang 1 yd under the surface
inline bool WishBelow(Input const& in)
{
    std::size_t const unitCount = in.units ? std::min(in.unitCount, UNITS_MAX) : 0;
    for (std::size_t e = 0; in.entries && e < std::min(in.entryCount, LIST_MAX); ++e)
    {
        Entry const& entry = in.entries[e];
        if (entry.kind != Kind::Within)
            continue;
        float z = entry.z;
        if (entry.anchor != Anchor::Point)
        {
            Unit const* const end = in.units + unitCount;
            Unit const* unit = std::find_if(in.units, end, [&](Unit const& one) { return one.id == entry.unitId; });
            if (unit == end)
                continue;
            if (entry.late && in.chased && in.chased->id == entry.unitId)
                unit = in.chased;
            z = unit->z;
        }
        else if (entry.span == Span::Map)
            continue;
        else if (entry.close && entry.span == Span::Space)
            return true;
        if (in.ceiling - z > WISH_BELOW_YARDS)
            return true;
    }
    return false;
}

// Whether the water rule decides a step, else the land rule on the mesh, for which the surface is floor. The caller
// knows whether the bot swims, and whether its place or one up to 1 yd below it is in a box. The land rule cannot lead
// under, so without a wish below, and in a flight, the surface is its own: a bot that has come up stays up. That is
// what lets the rule change only once in a world that stands still, though the two measure ranges differently
inline bool WaterDecides(Input const& in, bool swims, bool inBox)
{
    if (!swims || !inBox)
        return false;
    if (in.ceiling - in.bot.z > (in.memory.water ? UNDER_STILL_YARDS : UNDER_YARDS) ||
        (in.memory.water && STEERING_WATER_WRONG(WaterWishFlickers)))
        return true;
    std::size_t const count = in.entries ? std::min(in.entryCount, LIST_MAX) : 0;
    bool const flees =
        std::any_of(in.entries, in.entries + count, [](Entry const& entry) { return entry.kind == Kind::AwayFrom; });
    return !flees && WishBelow(in);
}

// What the land rule is handed after a step in water: it has no slants, so a last direction is the level one over the
// same bearing, and none after one straight up or down
inline Memory MemoryForLand(Memory memory)
{
    memory.water = false;
    std::uint8_t& last = memory.lastDirection;
    if (last >= DIRECTIONS && !STEERING_WATER_WRONG(WaterLastKept))
        last = last < STRAIGHT_UP ? static_cast<std::uint8_t>(3 * (last % 8)) : NO_DIRECTION;
    return memory;
}

enum class Ground : std::uint8_t
{
    Floor,
    NoFloor,  // the bot stands on no polygon: the report's no ground
    Unknown   // no mesh or no answer: refused
};

// The ground call's answer (§8, AS5a): the floor walked from the bot in the direction, up to the length asked
struct GroundAnswer
{
    Ground status = Ground::Unknown;
    float reached = 0.0f;
    float endX = 0.0f;
    float endY = 0.0f;
    float endZ = 0.0f;
};

// A candidate passes only when the floor reaches the whole stretch
inline bool Passes(GroundAnswer const& answer, float yards)
{
    return answer.status == Ground::Floor && answer.reached + REACH_SLACK_YARDS >= yards;
}

// The floor answers from the polygon nearest to a place. Beside an edge two polygons share, that may be the one the bot
// does not stand on, for a place's height is not quite the floor's: the walk then begins on the edge, and by a rounding
// step outside of its polygon, so it "ends" there though the floor goes on. A walk that goes less than NOWHERE_YARDS is
// asked again at the floor's height, then from so far ahead. Before a real edge it goes nowhere each time, or begins
// on the floor beyond it (a ledge's foot, a thin wall's far side): so an answer counts only if the walk back from its
// end arrives where the first one ended
constexpr float NOWHERE_YARDS = 0.1f;
constexpr std::array<float, 3> ASKED_AHEAD{0.0f, 0.05f, 0.1f};
constexpr float BACK_SLACK_YARDS = 0.05f;
constexpr float BACK_HEIGHT_YARDS = 0.5f;

// `ask(x, y, z, angle, yards)` returns a GroundAnswer: the floor walked straight from a place
template <typename Ask>
GroundAnswer GroundAgain(float x, float y, float z, float angle, float yards, Ask const& ask)
{
    GroundAnswer const first = ask(x, y, z, angle, yards);
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::GroundAskedOnce)
        return first;
#endif
    if (first.status != Ground::Floor || yards <= NOWHERE_YARDS || first.reached >= NOWHERE_YARDS)
        return first;
    for (float const ahead : ASKED_AHEAD)
    {
        GroundAnswer again =
            ask(x + ahead * std::cos(angle), y + ahead * std::sin(angle), first.endZ, angle, yards - ahead);
        if (again.status != Ground::Floor || again.reached < std::min(NOWHERE_YARDS, yards - ahead))
            continue;
        float const dx = first.endX - again.endX;
        float const dy = first.endY - again.endY;
        float const apart = std::sqrt(dx * dx + dy * dy);
        GroundAnswer const back = ask(again.endX, again.endY, again.endZ, std::atan2(dy, dx), apart);
        bool arrives = back.status == Ground::Floor && back.reached + BACK_SLACK_YARDS >= apart &&
                       std::fabs(back.endZ - first.endZ) <= BACK_HEIGHT_YARDS;
#ifdef STEERING_RULES_MUTANTS
        arrives = arrives || mutant == Mutant::GroundNotWalkedBack;
#endif
        if (!arrives)
            continue;
        again.reached += ahead;
        return again;
    }
    return first;
}

// The entries of one decision with their anchors resolved and grouped by rank, highest first
template <typename P>
struct PreparedAt
{
    Bot bot;
    Unit const* units = nullptr;
    std::size_t unitCount = 0;
    Unit const* chased = nullptr;
    std::array<Entry, ENTRIES_MAX> entries{};  // the list, then the defaults; the report's order
    std::size_t entryCount = 0;
    std::size_t listCount = 0;
    std::array<std::int8_t, ENTRIES_MAX> unitOf{};
    std::array<P, ENTRIES_MAX> offsets{};
    std::array<bool, ENTRIES_MAX> measured{};  // a range entry whose anchor is in the picture
    std::array<std::uint8_t, ENTRIES_MAX> byRank{};
    std::array<std::uint8_t, RANKS_MAX + 1> rankStart{};
    std::array<std::uint8_t, RANKS_MAX> ranks{};  // the ranks that hold a measured entry, highest first
    std::size_t rankCount = 0;
    std::array<bool, RANKS_MAX> keepOutRank{};
    bool canMove = false;
    float yards = 0.0f;                   // the order's stretch
    bool way = false;                     // a way lies under the move (Entry::way)
    float moveSeconds = HORIZON_SECONDS;  // the longest move: to the way's point
    bool flees = false;                   // a source states that the bot flees: an AwayFrom entry (AS.39)
    Point away;  // the filter (AS.40): the sum of the unit vectors from the points it flees from to the bot
    std::size_t candidates = DIRECTIONS;  // Input::candidates
    // The candidates along which the sum of the distances from the homes grows
    std::array<bool, CANDIDATES_MAX> gains{};
    std::array<bool, ENTRIES_MAX> neutral{};  // a fleeing bot's within whose point lies on no gaining heading (AS.47)
    float ceiling = std::numeric_limits<float>::max();  // Input::ceiling
};

using Prepared = PreparedAt<Point>;

// A place against an entry's anchor, or the way between two, as the entry measures it
inline Point InSpan(Entry const&, Point way) { return way; }
inline Point3 InSpan(Entry const& entry, Point3 const& way)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WaterFlat)
        return {way.x, way.y, 0.0f};
#endif
    if (entry.anchor != Anchor::Point || entry.span == Span::Space)
        return way;
    return entry.span == Span::Height ? Point3{0.0f, 0.0f, way.z} : Point3{way.x, way.y, 0.0f};
}

// Where a straight move of `yards` along a candidate takes the bot, from its place
template <typename P>
P StepAlong(PreparedAt<P> const& p, std::size_t candidate, float yards)
{
    P step = Scale(DirectionIn<P>(candidate), yards);
    if constexpr (IN_SPACE<P>)
        step.z = std::min(step.z, p.ceiling - p.bot.z);
    return step;
}

// The straight way from the bot to an entry's point, no higher than the ceiling
template <typename P>
P LineTo(PreparedAt<P> const& p, Entry const& entry)
{
    P const at = PlaceAt<P>(p.bot.x, p.bot.y, p.bot.z);
    return InSpan(entry, Sub(PlaceAt<P>(entry.x, entry.y, std::min(entry.z, p.ceiling)), at));
}

// The unit an entry is anchored on, as that entry has it (VP28)
template <typename P>
Unit const& UnitOfEntry(PreparedAt<P> const& p, std::size_t e)
{
    Unit const& unit = p.units[p.unitOf[e]];
    bool late = p.entries[e].late;
#ifdef STEERING_RULES_MUTANTS
    late = late || mutant == Mutant::EveryEntryLate;
#endif
    return late && p.chased && p.chased->id == unit.id ? *p.chased : unit;
}

// The filter of a fleeing bot (AS.40, F1 settled point 5): the sum of its planar distances from its chasers' homes. A
// direction gains when the sum's gradient leads within 90 degrees of it; the sum being convex, it then grows along the
// whole straight run. Where the vector vanishes none gains. WP63: a unit the bot flees from is taken where the near
// picture has it now, one the picture lacks at the entry's place, where its source last saw it.
// In water too it is the map's plane that counts: up and down gain nothing, a slant by its bearing
template <typename P>
void PrepareFilter(PreparedAt<P>& p)
{
    p.flees = false;
    p.away = {};
    for (std::size_t e = 0; e < p.listCount; ++e)
    {
        Entry& entry = p.entries[e];
        if (entry.kind != Kind::AwayFrom)
            continue;
        p.flees = true;
        bool bound = entry.anchor == Anchor::Unit;
#ifdef STEERING_RULES_MUTANTS
        bound = bound && mutant != Mutant::FleesFromOldPlace;
#endif
        for (std::size_t u = 0; bound && u < p.unitCount; ++u)
            if (p.units[u].id == entry.unitId)
            {
                entry.x = p.units[u].x;
                entry.y = p.units[u].y;
                break;
            }
        Point const from = Sub(Point{p.bot.x, p.bot.y}, Point{entry.x, entry.y});
        float const yards = Length(from);
        if (yards >= HOME_NEAR_YARDS)
            p.away = Add(p.away, Scale(from, 1.0f / yards));
    }
    for (std::size_t c = 0; c < p.candidates; ++c)
        p.gains[c] = p.flees && Dot(Level(DirectionIn<P>(c)), p.away) > GAIN_TOLERANCE;
#ifdef STEERING_RULES_MUTANTS
    if constexpr (IN_SPACE<P>)
        if (mutant == Mutant::WaterFilterInSpace)
        {
            Point3 away;
            for (std::size_t e = 0; e < p.listCount; ++e)
            {
                Entry const& entry = p.entries[e];
                Point3 const from =
                    Sub(Point3{p.bot.x, p.bot.y, p.bot.z}, Point3{entry.x, entry.y, std::min(entry.z, p.ceiling)});
                if (entry.kind == Kind::AwayFrom && Length(from) >= HOME_NEAR_YARDS)
                    away = Add(away, Scale(from, 1.0f / Length(from)));
            }
            for (std::size_t c = 0; c < p.candidates; ++c)
                p.gains[c] = p.flees && Dot(DirectionIn<P>(c), away) > GAIN_TOLERANCE;
        }
#endif
}

// The move of a bot on a way ends at the way's point at the latest
template <typename P>
void PrepareWay(PreparedAt<P>& p)
{
    for (std::size_t e = 0; e < p.listCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (!entry.way || entry.kind != Kind::Within || entry.anchor != Anchor::Point || p.flees)
            continue;
        p.way = true;
        float const yards = Length(LineTo(p, entry));
        if (p.canMove)
            p.moveSeconds = std::min(p.moveSeconds, yards / p.bot.speed);
    }
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WayKeepOutsWhole)
        p.way = false;
    if (mutant == Mutant::WayMoveWhole)
        p.moveSeconds = HORIZON_SECONDS;
#endif
}

// Each entry's unit and the ranks' lists, from the entries as they are
template <typename P>
void Group(PreparedAt<P>& p)
{
    p.rankCount = 0;
    p.keepOutRank = {};
    p.measured = {};
    std::array<std::uint8_t, RANKS_MAX> counts{};
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry& entry = p.entries[e];
        entry.rank = std::min(entry.rank, static_cast<std::uint8_t>(RANKS_MAX - 1));
        p.unitOf[e] = NO_UNIT;
        if (entry.kind != Kind::FartherThan && entry.kind != Kind::Within)
            continue;
        if (entry.anchor != Anchor::Point)
        {
            std::size_t u = 0;
            while (u < p.unitCount && p.units[u].id != entry.unitId)
                ++u;
            if (u == p.unitCount)
                continue;
            p.unitOf[e] = static_cast<std::int8_t>(u);
            if (entry.anchor == Anchor::Offset)
            {
                float const c = std::cos(UnitOfEntry(p, e).facing);
                float const s = std::sin(UnitOfEntry(p, e).facing);
                p.offsets[e] = PlaceAt<P>(c * entry.x - s * entry.y, s * entry.x + c * entry.y, 0.0f);
            }
        }
        p.measured[e] = true;
        // AS.47: a within draws a fleeing bot only towards a point on a gaining heading; else it is equal for every
        // option at its rank, measured and reported as before. Where the filter's vector vanishes no point gains
        p.neutral[e] = false;
        bool const bearing = !IN_SPACE<P> || entry.anchor != Anchor::Point || entry.span != Span::Height ||
                             STEERING_WATER_WRONG(WaterLevelNeutral);
        if (p.flees && bearing && entry.kind == Kind::Within)
        {
            Point at{entry.x, entry.y};
            if (entry.anchor != Anchor::Point)
            {
                Unit const& unit = UnitOfEntry(p, e);
                at = {unit.x, unit.y};
                if (entry.anchor == Anchor::Offset)
                    at = Add(at, Level(p.offsets[e]));
            }
            Point const to = Sub(at, Point{p.bot.x, p.bot.y});
            float const yards = Length(to);
            p.neutral[e] = yards < HOME_NEAR_YARDS || Dot(to, p.away) <= GAIN_TOLERANCE * yards;
#ifdef STEERING_RULES_MUTANTS
            p.neutral[e] = p.neutral[e] && mutant != Mutant::TrailBehind;
#endif
        }
        ++counts[entry.rank];
        if (entry.kind == Kind::FartherThan)
            p.keepOutRank[entry.rank] = true;
    }
    std::uint8_t start = 0;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
    {
        p.rankStart[r] = start;
        start = static_cast<std::uint8_t>(start + counts[r]);
        if (counts[r])
            p.ranks[p.rankCount++] = static_cast<std::uint8_t>(r);
    }
    p.rankStart[RANKS_MAX] = start;
    std::array<std::uint8_t, RANKS_MAX> fill{};
    std::copy_n(p.rankStart.begin(), RANKS_MAX, fill.begin());
    for (std::size_t e = 0; e < p.entryCount; ++e)
        if (p.measured[e])
            p.byRank[fill[p.entries[e].rank]++] = static_cast<std::uint8_t>(e);
}

template <typename P>
void Prepare(Input const& in, PreparedAt<P>& p)
{
    p.bot = in.bot;
    p.ceiling = in.ceiling;
    if constexpr (IN_SPACE<P>)
        p.bot.z = std::min(p.bot.z, p.ceiling);
    p.units = in.units;
    p.unitCount = in.units ? std::min(in.unitCount, UNITS_MAX) : 0;
    p.chased = in.chased;
    p.candidates = std::min(in.candidates, IN_SPACE<P> ? DIRECTIONS_IN_SPACE : DIRECTIONS);
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WaterOnLand)
        p.candidates = DIRECTIONS_IN_SPACE;
#endif
    p.listCount = in.entries ? std::min(in.entryCount, LIST_MAX) : 0;
    std::copy_n(in.entries, p.listCount, p.entries.begin());
    PrepareFilter(p);
    p.entryCount =
        p.listCount + AddDefaults(p.units, p.unitCount, p.entries.data(), p.listCount, in.defaultRank, in.bot.petYards,
                                  p.flees, p.entries.data() + p.listCount, ENTRIES_MAX - p.listCount, IN_SPACE<P>);
    p.canMove = in.bot.canMove && (!in.bot.carried || STEERING_JUMP_WRONG(JumpStopped)) && in.bot.speed > 0.0f;
    PrepareWay(p);
    p.yards = in.bot.speed * std::min(ORDER_SECONDS, p.moveSeconds);
    Group(p);
}

// A candidate's stops (§6.3 as built): the bot moves along it for k of the horizon's intervals, then stands. Every
// (candidate, stop) and standing is one option of the narrowing, so a candidate is worth its best stop. Only these
// three functions know how an option is laid out; stops count from 0, and standing has the one
using Option = std::uint16_t;
constexpr std::size_t STOPS = INTERVALS;

constexpr Option OptionOf(std::size_t candidate, std::size_t stop)
{
    return static_cast<Option>(candidate * STOPS + stop);
}

constexpr std::size_t CandidateOf(Option option) { return option / STOPS; }
constexpr std::size_t StopOf(Option option) { return option % STOPS; }

constexpr Option STANDING_OPTION = OptionOf(STANDING, 0);
constexpr std::size_t OPTIONS = STANDING_OPTION + 1u;
static_assert(OPTIONS <= std::numeric_limits<Option>::max(), "an option has room in its type");
using OptionSet = std::array<Option, OPTIONS>;

// The bot's places at the ends of the horizon's intervals: along a candidate for `stop` intervals and `most` seconds,
// then standing; in water never above the ceiling
template <typename P>
void BotTrack(Bot const& bot, std::size_t candidate, P* track, std::size_t stop = INTERVALS,
              float most = HORIZON_SECONDS, [[maybe_unused]] float ceiling = std::numeric_limits<float>::max())
{
    P const velocity = Scale(DirectionIn<P>(candidate), bot.speed);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        track[k] = Add(PlaceAt<P>(bot.x, bot.y, bot.z),
                       Scale(velocity, std::min(static_cast<float>(std::min(k, stop)) * INTERVAL_SECONDS, most)));
        if constexpr (IN_SPACE<P>)
            track[k].z = STEERING_WATER_WRONG(WaterThroughSurface) ? track[k].z : std::min(track[k].z, ceiling);
    }
}

inline bool Chases(Unit const& unit)
{
    bool chases = unit.targetsBot && unit.allowedSpeed > 0.0f;
#ifdef STEERING_RULES_MUTANTS
    chases = chases && mutant != Mutant::ChaserStraight;
#endif
    return chases;
}

constexpr float CLOSING_COS = 0.5f;  // a move within 60 degrees of the way to the bot closes on it

// Whether an entry's track lets its unit close on the bot. Where the bot wants to be near the unit, or near a place
// that moves with it, only one that comes now does: an enemy that targets the bot may stand and cast, run from it, or
// wait for it as it waits for the enemy
template <typename P>
bool AnchorChases(Entry const& entry, Unit const& unit, P bot)
{
    if (!Chases(unit))
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WaitsForAnyChaser)
        return true;
#endif
    if (entry.kind != Kind::Within)
        return true;
    P const way = Sub(bot, PlaceAt<P>(unit.x, unit.y, unit.z));
    P const velocity = VelocityIn<P>(unit);
    return unit.moving && Dot(way, velocity) > CLOSING_COS * Length(way) * Length(velocity);
}

// A unit's predicted places (§6.2): along its velocity, or, when it targets the bot, closing on the bot's predicted
// place at its allowed speed and stopping where its chase ends (invariant 6). Not at its strike reach: the engine's
// chaser comes on to its hitboxes, so a keep-out of the strike reach would never look broken (AS5d's hold-range). One
// that cannot come to where the bot is goes no farther than its shore (WM13)
template <typename P>
void UnitTrack(Unit const& unit, P const* bot, P* track, bool chases)
{
    track[0] = PlaceAt<P>(unit.x, unit.y, unit.z);
    if (chases)
    {
        float const stride = unit.allowedSpeed * INTERVAL_SECONDS;
        float left = STEERING_WATER_WRONG(ShoreIgnored) ? NO_SHORE_YARDS : unit.shoreYards;
        for (std::size_t k = 1; k <= INTERVALS; ++k)
        {
            P to = Sub(bot[k], track[k - 1]);
#ifdef STEERING_RULES_MUTANTS
            if constexpr (IN_SPACE<P>)
                if (mutant == Mutant::WaterChaserLevel)
                    to.z = 0.0f;
#endif
            float const distance = Length(to);
            float const step = std::min(left, std::min(stride, std::max(0.0f, distance - unit.closesTo)));
            left -= step;
            track[k] = distance > 0.0f ? Add(track[k - 1], Scale(to, step / distance)) : track[k - 1];
        }
        return;
    }
    P const velocity = VelocityIn<P>(unit);
    for (std::size_t k = 1; k <= INTERVALS; ++k)
        track[k] = Add(track[0], Scale(velocity, static_cast<float>(k) * INTERVAL_SECONDS));
}

template <typename P>
void UnitTrack(Unit const& unit, P const* bot, P* track)
{
    UnitTrack(unit, bot, track, Chases(unit));
}

template <typename P>
void AnchorTrack(PreparedAt<P> const& p, std::size_t e, P const* bot, P* track)
{
    Entry const& entry = p.entries[e];
    if (entry.anchor == Anchor::Point)
    {
        for (std::size_t k = 0; k <= INTERVALS; ++k)
            track[k] = PlaceAt<P>(entry.x, entry.y, entry.z);
        return;
    }
    Unit const& unit = UnitOfEntry(p, e);
    UnitTrack(unit, bot, track, AnchorChases(entry, unit, bot[0]));
    if (entry.anchor == Anchor::Offset)
        for (std::size_t k = 0; k <= INTERVALS; ++k)
            track[k] = Add(track[k], p.offsets[e]);
}

// How far an entry is broken at a distance between the bot and its anchor
inline float Depth(Entry const& entry, float distance)
{
    return entry.kind == Kind::FartherThan ? std::max(0.0f, entry.range - distance)
                                           : std::max(0.0f, distance - entry.range);
}

// The part of a straight way relative to the bot, as shares of it
struct Share
{
    float from = 0.0f;
    float to = 1.0f;
    bool any = true;
};

// Cuts a keep-out's relative way from a to b to the part within the entry's height band: the engine lets a creature
// start only there. On land the list's making asks the band (InBandAndSight), and nothing is cut
inline Share CutToBand(Entry const&, Point&, Point&) { return {}; }
inline Share CutToBand(Entry const& entry, Point3& a, Point3& b)
{
    Share share;
    if (entry.band >= NO_BAND_YARDS)
        return share;
    float const rise = b.z - a.z;
    if (rise == 0.0f)
    {
        share.any = std::fabs(a.z) <= entry.band;
        return share;
    }
    float const low = (-entry.band - a.z) / rise;
    float const high = (entry.band - a.z) / rise;
    share.from = std::max(0.0f, std::min(low, high));
    share.to = std::min(1.0f, std::max(low, high));
    share.any = share.from <= share.to;
    Point3 const start = a;
    Point3 const way = Sub(b, a);
    if (share.from > 0.0f)
        a = Add(start, Scale(way, share.from));
    if (share.to < 1.0f)
        b = Add(start, Scale(way, share.to));
    return share;
}

// How far an entry is broken with its anchor at a place relative to the bot
template <typename P>
float DepthAt(Entry const& entry, P gap)
{
    if (entry.kind == Kind::FartherThan && !CutToBand(entry, gap, gap).any)
        return 0.0f;
    return Depth(entry, Length(gap));
}

// The nearest the anchor comes to the bot while both move straight from a to b (relative places)
template <typename P>
float SegmentMin(P a, P b)
{
    P const d = Sub(b, a);
    float const length2 = Dot(d, d);
    float const t = length2 > 0.0f ? std::clamp(-Dot(a, d) / length2, 0.0f, 1.0f) : 0.0f;
    return Length(Add(a, Scale(d, t)));
}

// ... within the entry's height band; the largest number where it stays out of it
template <typename P>
float NearestInBand(Entry const& entry, P a, P b)
{
    return CutToBand(entry, a, b).any ? SegmentMin(a, b) : std::numeric_limits<float>::max();
}

// A keep-out's distance in one interval: its end, or the closest approach inside it when that is nearer. The start
// is the previous interval's end, so a bot inside a disc that leaves it at once counts only what it still lacks
template <typename P>
float SegmentKeepOut(P a, P b)
{
    P const d = Sub(b, a);
    float const length2 = Dot(d, d);
    float const t = length2 > 0.0f ? -Dot(a, d) / length2 : 0.0f;
    return t > 0.0f && t < 1.0f ? Length(Add(a, Scale(d, t))) : Length(b);
}

// One interval's depth of an entry, from the anchor's place relative to the bot at the interval's start (a) and end
// (b). A keep-out counts its nearest point after the start, so a pass through a disc between two samples is seen and
// a bot inside one mends it by leaving soonest; a within counts its farthest point, so it counts as soon as it would
// break.
template <typename P>
float Term(Entry const& entry, P a, P b)
{
    if (entry.kind == Kind::Within)
        return std::max(0.0f, std::max(Length(a), Length(b)) - entry.range);
    Share const part = CutToBand(entry, a, b);
    if (!part.any)
        return 0.0f;
    // Where the way comes into the band is no interval's end: it counts here or nowhere
    bool const enters = part.from > 0.0f && !STEERING_WATER_WRONG(WaterBandEntry);
    float const nearest = enters ? SegmentMin(a, b) : SegmentKeepOut(a, b);
    if (entry.whole)
        return nearest < entry.range ? entry.range : 0.0f;
    return std::max(0.0f, entry.range - nearest);
}

// The measure (§6.3, as built): the mean of the interval depths over the horizon, along a bot track that may stop; a
// farther than of fewer intervals (a fleeing bot's default, AS.41) over the first of them
template <typename P>
float Break(Entry const& entry, P const* anchor, P const* bot)
{
    std::size_t const intervals =
        entry.kind == Kind::FartherThan ? std::clamp<std::size_t>(entry.intervals, 1, INTERVALS) : INTERVALS;
    float sum = 0.0f;
    for (std::size_t k = 1; k <= intervals; ++k)
        sum += Term(entry, InSpan(entry, Sub(anchor[k - 1], bot[k - 1])), InSpan(entry, Sub(anchor[k], bot[k])));
    return sum / static_cast<float>(intervals);
}

// One rank's break for a candidate that stops after `stop` intervals: the sum of its entries' breaks. A keep-out is
// measured on the whole move, whatever the stop, so the bot does not walk into a corner it could only stop in; a
// within on the move that stops, and with a way under the move (Entry::way) a keep-out too. Computed on its own, track
// by track; the rule computes the same numbers for every stop at once (StopBreaks).
template <typename P>
float RankBreak(PreparedAt<P> const& p, std::size_t candidate, std::size_t rank, std::size_t stop = INTERVALS)
{
    std::array<P, INTERVALS + 1> bot;
    std::array<P, INTERVALS + 1> anchor;
    float sum = 0.0f;
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        if (p.neutral[p.byRank[i]])
            continue;  // equal for every option (AS.47)
        Entry const& entry = p.entries[p.byRank[i]];
        BotTrack(p.bot, candidate, bot.data(), entry.kind == Kind::Within || p.way ? stop : INTERVALS, p.moveSeconds,
                 p.ceiling);
        AnchorTrack(p, p.byRank[i], bot.data(), anchor.data());
        sum += Break(entry, anchor.data(), bot.data());
    }
    return sum;
}

// One rank's breaks for every stop of a candidate (out[s - 1] for stop s). A keep-out without a way under the move, and
// standing, has one value for every stop. For the others, an anchor that does not chase moves the same for every stop,
// so the moving intervals are shared and only the standing tail is added per stop; a chaser follows the bot's stop, so
// its track is played per stop.
template <typename P>
void StopBreaks(PreparedAt<P> const& p, std::size_t candidate, std::size_t rank, float* out)
{
    std::array<P, INTERVALS + 1> bot;
    std::array<P, INTERVALS + 1> anchor;
    BotTrack(p.bot, candidate, bot.data(), INTERVALS, p.moveSeconds, p.ceiling);
    std::fill_n(out, STOPS, 0.0f);
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        std::size_t const e = p.byRank[i];
        if (p.neutral[e])
            continue;  // equal for every option (AS.47)
        Entry const& entry = p.entries[e];
        if (candidate == STANDING || (entry.kind != Kind::Within && !p.way))
        {
            AnchorTrack(p, e, bot.data(), anchor.data());
            float const value = Break(entry, anchor.data(), bot.data());
            for (std::size_t s = 0; s < STOPS; ++s)
                out[s] += value;
            continue;
        }
        if ((entry.anchor != Anchor::Point && AnchorChases(entry, UnitOfEntry(p, e), bot[0])) ||
            entry.intervals < INTERVALS)
        {
            std::array<P, INTERVALS + 1> stopped;
            for (std::size_t s = 1; s <= STOPS; ++s)
            {
                BotTrack(p.bot, candidate, stopped.data(), s, p.moveSeconds, p.ceiling);
                AnchorTrack(p, e, stopped.data(), anchor.data());
                out[s - 1] += Break(entry, anchor.data(), stopped.data());
            }
            continue;
        }
        AnchorTrack(p, e, bot.data(), anchor.data());
        float moving = 0.0f;
        for (std::size_t s = 1; s <= STOPS; ++s)
        {
            moving += Term(entry, InSpan(entry, Sub(anchor[s - 1], bot[s - 1])), InSpan(entry, Sub(anchor[s], bot[s])));
            float sum = moving;
            for (std::size_t k = s + 1; k <= INTERVALS; ++k)
                sum += Term(entry, InSpan(entry, Sub(anchor[k - 1], bot[s])), InSpan(entry, Sub(anchor[k], bot[s])));
            out[s - 1] += sum / static_cast<float>(INTERVALS);
        }
    }
}

enum class Move : std::uint8_t
{
    None,  // no order: the list is empty, the bot cannot move, it stands on no ground, or it flees and has no way
    Stand,
    Go,
    Jump  // the run-up and the arc: one move, which nothing turns or stops until it lands
};

// Whether the layer moves the bot
inline bool Moves(Move move) { return move == Move::Go || move == Move::Jump; }

// How a jump leaves the ground
enum class TakeOff : std::uint8_t
{
    RunOff,  // walks on over the edge
    Jump
};

enum class State : std::uint8_t
{
    Inactive,
    Held,
    Pressed,
    Blocked,
    NoProgress,
    CannotMove,
    NoGround,
    NoWay,   // a fleeing bot, free to move, whose ground refused every direction: no move (AS.39; the flight is caught)
    Carried  // a spell's movement carries the bot (AT.8): no move; before every other state
};

enum class EntryState : std::uint8_t
{
    Holds,
    BreaksIn,
    Broken,
    NoAnchor,  // its unit is not in the near picture: not measured
    Override   // an entry that measures nothing: DefaultRank, DefaultDrop, AwayFrom
};

struct EntryReport
{
    EntryState state = EntryState::Holds;
    float seconds = 0.0f;  // BreaksIn: when, on the decided movement
    float yards = 0.0f;    // Broken: by how much now
    bool closing = false;  // Broken: whether the decided movement mends it
};

struct Decision
{
    Move move = Move::None;
    std::uint8_t candidate = NO_DIRECTION;
    float angle = 0.0f;  // in water the bearing; the bot's facing for a move straight up or down
    float yards = 0.0f;  // the order's stretch, passed in full by the ground; a jump's run-up
    float endX = 0.0f;   // the end the ground returned, with its height; a jump's landing
    float endY = 0.0f;
    float endZ = 0.0f;
    bool last = false;  // a close within's last stretch: it ends at the point, so a longer order gives way to it
    // A jump's: how it takes off, the seconds from the order to the landing, the share of the current health it costs
    TakeOff takeOff = TakeOff::RunOff;
    float seconds = 0.0f;
    float damage = 0.0f;
};

// A fresh creature whose radius the decided step enters (AS27b): an enemy free on its place that does not fight the
// bot, its layer default (§4) broken on the order's stretch; the nearest the step comes to its centre
struct Entered
{
    std::uint64_t id = 0;
    float yards = 0.0f;
    bool casts = false;  // marked as attacking from range: it fights from where it stands (AS.41)
};

constexpr std::size_t ENTERED_MAX = 4;
static_assert(ORDER_SECONDS == INTERVAL_SECONDS, "the order's stretch is the first interval of the bot's track");

struct Report
{
    State state = State::Inactive;
    bool noProgress = false;
    bool flees = false;         // a source stated that the bot flees (an AwayFrom entry, AS.39)
    std::uint32_t stuckMs = 0;  // since the highest broken rank last improved
    std::uint32_t quietMs = 0;  // since a keep-out last narrowed the choice
    std::array<EntryReport, ENTRIES_MAX> entries{};
    std::array<Entered, ENTERED_MAX> entered{};  // the first ENTERED_MAX in the entries' order
    std::uint8_t enteredCount = 0;
};

template <typename P>
struct OutputAt
{
    Decision decision;
    Report report;
    Memory memory;
    PreparedAt<P> prepared;
    std::uint32_t groundTests = 0;
    std::uint32_t refused = 0;
    std::uint32_t measured = 0;   // rank breaks computed
    bool committed = false;       // the commitment kept the heading against the ranks' turn
    bool rests = false;           // the bot goes to and fro, and stands instead (GoesToAndFro)
    bool looked = false;          // ... or asked the ground ahead for it: one ground test more
    std::uint32_t fleeLooks = 0;  // a fleeing bot's asks for the ground a second ahead: as many ground tests more
    DirectionSet endsSoon;        // the candidates whose ground ends within that second
    DirectionSet closed;          // in water: the directions the water or the surface refused (Wobbles)
    std::uint32_t arcs = 0;       // the directions asked for a jump
    std::uint32_t flown = 0;      // ... and the arcs flown for them, at most JUMP_ARCS each
};

using Output = OutputAt<Point>;

// The breaks two candidates may differ by and be equal at a rank: the tolerance, but no more than the best break
// itself, so a rank some candidate keeps is kept, and the limit has no jump where the best reaches zero
inline float Tolerance(float best) { return std::max(KEPT_YARDS, std::min(RANK_TOLERANCE_YARDS, best)); }

// Keeps the candidates equal to the best at this rank, or to a better one from outside the set
template <typename Value>
std::size_t Keep(OptionSet& set, std::size_t count, Value&& value, float best = std::numeric_limits<float>::max())
{
    for (std::size_t i = 0; i < count; ++i)
        best = std::min(best, value(set[i]));
    float const limit = best + Tolerance(best);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (value(set[i]) <= limit)
            set[kept++] = set[i];
    return kept;
}

// §6.4: rank by rank from the highest, by filtering (a tolerance is not transitive, so no sort)
template <typename P, typename BreakAt>
std::size_t Narrow(PreparedAt<P> const& p, OptionSet& set, std::size_t count, BreakAt& breakAt, bool& pushed)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::RanksSummed)
        return Keep(set, count,
                    [&](Option c)
                    {
                        float sum = 0.0f;
                        for (std::size_t i = 0; i < p.rankCount; ++i)
                            sum += breakAt(c, p.ranks[i]);
                        return sum;
                    });
#endif
    for (std::size_t i = 0; i < p.rankCount && count > 1; ++i)
    {
        std::size_t rank = p.ranks[i];
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::RanksReversed)
            rank = p.ranks[p.rankCount - 1 - i];
#endif
        if (p.keepOutRank[rank])
            for (std::size_t j = 0; j < count && !pushed; ++j)
                pushed = breakAt(set[j], rank) > KEPT_YARDS;
        count = Keep(set, count, [&](Option c) { return breakAt(c, rank); });
    }
    return count;
}

// §6.5 among the options left: standing if it is one of them; else the smallest turn from the last direction (none
// for the last direction itself; from the facing when the bot stood); else the lowest index. A direction is one of
// them when any of its stops is. The hold (`Holds`) is asked first.
template <typename P = Point>
std::size_t Tie(OptionSet const& set, std::size_t count, std::uint8_t last, float facing)
{
    bool standing = false;
    bool lastIn = false;
    for (std::size_t i = 0; i < count; ++i)
    {
        standing = standing || set[i] == STANDING_OPTION;
        lastIn = lastIn || CandidateOf(set[i]) == last;
    }
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::TiesByOrder)
        return CandidateOf(set[0]);
    if (mutant == Mutant::LastOverStanding && lastIn)
        return last;
#endif
    if (standing)
        return STANDING;
    if (lastIn)
        return last;
    // In water the facing is level, so a bot that stood takes a level direction before an equally good slant
    P heading;
    float from = 0.0f;
    if constexpr (IN_SPACE<P>)
        heading = last != NO_DIRECTION ? DirectionIn<P>(last) : P{std::cos(facing), std::sin(facing), 0.0f};
    else
        from = last != NO_DIRECTION ? AngleOf(last) : facing;
    std::size_t best = CandidateOf(set[0]);
    float bestTurn = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < count; ++i)
    {
        std::size_t const candidate = CandidateOf(set[i]);
        float turn = 0.0f;
        if constexpr (IN_SPACE<P>)
            turn = -Dot(DirectionIn<P>(candidate), heading);
        else
            turn = std::fabs(std::remainder(AngleOf(candidate) - from, TWO_PI));
        if (turn < bestTurn - 1e-5f)
        {
            bestTurn = turn;
            best = candidate;
        }
    }
    return best;
}

// §6.5 the hold (AS.22): over the options the narrowing started from, some stop of the last direction keeps every rank
// the best keeps and is no more than HOLD_YARDS worse than the best at each rank broken anyway. The best at a rank is
// that of the ordinary narrowing down to it.
// In water the next direction is up to 47 degrees off and not 15, and the bot would swim to and fro between two of them
// that serve two broken ranks. So there an option the last direction beats at a broken rank does not speak against it
// at a lower one.
// A bot that goes to and fro asks it for standing, which gets no yard at a rank with a keep-out
template <typename P, typename BreakAt>
bool Holds(PreparedAt<P> const& p, OptionSet set, std::size_t count, std::size_t last, BreakAt& breakAt)
{
    std::array<Option, STOPS> held{};
    std::size_t heldCount = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (CandidateOf(set[i]) == last)
            held[heldCount++] = set[i];
    [[maybe_unused]] OptionSet rivals;
    [[maybe_unused]] std::size_t rivalCount = count;
    if constexpr (IN_SPACE<P>)
        rivals = set;
    for (std::size_t i = 0; i < p.rankCount && heldCount; ++i)
    {
        std::size_t const rank = p.ranks[i];
        float best = std::numeric_limits<float>::max();
        for (std::size_t j = 0; j < count; ++j)
            best = std::min(best, breakAt(set[j], rank));
        bool const yard = best > KEPT_YARDS &&
                          (last != STANDING || !p.keepOutRank[rank] || STEERING_WATER_WRONG(SwingRestsInKeepOut));
        float margin = yard ? HOLD_YARDS : Tolerance(best);
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::HoldAtKeptRank)
            margin = HOLD_YARDS;
#endif
        float limit = best + margin;
        auto const value = [&](Option c) { return breakAt(c, rank); };
        if constexpr (IN_SPACE<P>)
            if (!STEERING_WATER_WRONG(WaterHoldLand))
            {
                float rival = std::numeric_limits<float>::max();
                for (std::size_t j = 0; j < rivalCount; ++j)
                    rival = std::min(rival, value(rivals[j]));
                for (std::size_t j = 0; j < heldCount; ++j)
                    rival = std::min(rival, value(held[j]));
                rivalCount = Keep(rivals, rivalCount, value, rival);
                if (yard)
                    limit = rival + margin;
            }
        std::size_t kept = 0;
        for (std::size_t j = 0; j < heldCount; ++j)
            if (breakAt(held[j], rank) <= limit)
                held[kept++] = held[j];
        heldCount = kept;
        count = Keep(set, count, value);
    }
    return heldCount > 0;
}

// Whether a bot that would take `pick` goes to and fro. A kept heading takes it past the best place, and so does the
// one back. It then stands at the first place no more than the hold's yard worse than the best option (`Holds`)
inline bool GoesToAndFro(Memory const& memory, Point3 const& place, std::size_t pick)
{
    Swing const& swing = memory.swing;
    bool const closeBy = Length(Sub(place, swing.at)) <= HOLD_YARDS;
    if (memory.lastDirection == NO_DIRECTION)
        return swing.again && closeBy;
    if (STEERING_WATER_WRONG(SwingRestsAtOnce) && swing.from == pick && swing.to == memory.lastDirection)
        return true;
    return swing.again || (swing.from == memory.lastDirection && swing.to == pick && closeBy);
}

// The turns after a step: `rests`, it stood because it goes to and fro; `pick`, NO_DIRECTION when it did not walk
inline void NoteSwing(Memory& memory, Point3 const& place, std::uint8_t pick, bool rests)
{
    Swing& swing = memory.swing;
    std::uint8_t const last = memory.lastDirection;
    if (rests)
    {
        swing.again = true;
        swing.at = place;
    }
    else if (pick == NO_DIRECTION || last == NO_DIRECTION)
        swing = {};
    else if (pick != last && (swing.from != pick || swing.to != last))
    {
        bool const same = swing.from == last && swing.to == pick && Length(Sub(place, swing.at)) <= HOLD_YARDS;
        swing = {last, pick, same, same ? swing.at : place};
    }
}

// How long a bot keeps a heading, by its place between the worst (0) and the best (1)
inline std::uint32_t CommitMs(float position)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::CommitSkillSwapped)
        position = 1.0f - position;
#endif
    return COMMIT_WORST_MS -
           static_cast<std::uint32_t>(
               std::lround(static_cast<float>(COMMIT_WORST_MS - COMMIT_BEST_MS) * std::clamp(position, 0.0f, 1.0f)));
}

// The directions between two of them, the short way round
inline std::size_t StepsApart(std::size_t a, std::size_t b)
{
    std::size_t const steps = a > b ? a - b : b - a;
    return std::min(steps, DIRECTIONS - steps);
}

// Whether a turn is one that a commitment holds back
template <typename P>
bool TurnsFar(std::size_t from, std::size_t to)
{
    if constexpr (IN_SPACE<P>)
        return Dot(DirectionIn<P>(from), DirectionIn<P>(to)) <
               (STEERING_WATER_WRONG(WaterCommitLand) ? 0.8660254f : COMMIT_FREE_COS);
    else
        return StepsApart(DirectionOf(from), DirectionOf(to)) > COMMIT_FREE_STEPS;
}

// Whether the heading meets harmful ground, or comes nearer inside the circle of a creature that is not in the fight (a
// layer default, without its margin), within COMMIT_LOOK_SECONDS. The wall is the ground test's
template <typename P>
bool HeadingMeets(PreparedAt<P> const& p, std::size_t heading, std::uint8_t dangerRank)
{
    P const bot = StepAlong(p, heading, p.bot.speed * std::min(COMMIT_LOOK_SECONDS, p.moveSeconds));
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (entry.kind != Kind::FartherThan || !p.measured[e])
            continue;
        bool danger = entry.rank == dangerRank;
        bool fresh = entry.source == DEFAULT_SOURCE && entry.anchor == Anchor::Unit;
#ifdef STEERING_RULES_MUTANTS
        danger = danger && mutant != Mutant::CommitIntoDanger;
        fresh = fresh && mutant != Mutant::CommitIntoFresh;
#endif
        if (!danger && !fresh)
            continue;
        P from = PlaceAt<P>(entry.x, entry.y, entry.z);
        P moved;
        if (entry.anchor != Anchor::Point)
        {
            Unit const& unit = p.units[p.unitOf[e]];
            from = PlaceAt<P>(unit.x, unit.y, unit.z);
            moved = Scale(VelocityIn<P>(unit), COMMIT_LOOK_SECONDS);
            if (entry.anchor == Anchor::Offset)
                from = Add(from, p.offsets[e]);
        }
        P const a = InSpan(entry, Sub(from, PlaceAt<P>(p.bot.x, p.bot.y, p.bot.z)));
        P const b = InSpan(entry, Sub(Add(a, moved), bot));
        if (danger && NearestInBand(entry, a, b) < entry.range)
            return true;
        if (!fresh)
            continue;
        float const circle = p.units[p.unitOf[e]].aggroReach + std::max(0.0f, p.bot.petYards);
        float const nearest = NearestInBand(entry, a, b);
        P start = a;
        P same = a;
        if (nearest < circle && (!CutToBand(entry, start, same).any || nearest < Length(a) - KEPT_YARDS))
            return true;
    }
    return false;
}

// The nearest an anchor comes to a bot that walks the points at its speed and then stands, over `seconds`; the anchor
// moves straight between its places at the ends of the horizon's intervals
inline float NearestOnWalk(Point const* points, std::size_t count, float speed, float seconds, Point const* anchor)
{
    Point bot = points[0];
    std::size_t next = 1;
    float now = 0.0f;
    float nearest = std::numeric_limits<float>::max();
    for (std::size_t k = 0; k < INTERVALS; ++k)
    {
        float const begin = static_cast<float>(k) * INTERVAL_SECONDS;
        float const end = std::min(begin + INTERVAL_SECONDS, seconds);
        auto const at = [&](float time)
        { return Add(anchor[k], Scale(Sub(anchor[k + 1], anchor[k]), (time - begin) / INTERVAL_SECONDS)); };
        while (now < end)
        {
            Point to = bot;
            float then = end;
            if (next < count)
            {
                float const arrives = now + Length(Sub(points[next], bot)) / speed;
                if (arrives <= end)
                {
                    to = points[next++];
                    then = arrives;
                }
                else
                    to = Add(bot, Scale(Sub(points[next], bot), (end - now) / (arrives - now)));
            }
            nearest = std::min(nearest, SegmentMin(Sub(at(now), bot), Sub(at(then), to)));
            bot = to;
            now = then;
        }
        if (end >= seconds)
            break;
    }
    return nearest;
}

// Whether an order walked along `points` (the bot's place, the turn, the order's end; AV9b) goes into no keep-out
// deeper than the straight order to the same end does in the same time: the decision measured only that one
inline bool CurveKeeps(Prepared const& p, Point const* points, std::size_t count)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::CurveUnasked)
        return true;
#endif
    if (count < 2 || p.bot.speed <= 0.0f)
        return true;
    std::array<Point, 2> const straight{points[0], points[count - 1]};
    float const yards = Length(Sub(straight[1], straight[0]));
    float walk = 0.0f;
    for (std::size_t i = 1; i < count; ++i)
        walk += Length(Sub(points[i], points[i - 1]));
    float const seconds = std::min(walk / p.bot.speed, HORIZON_SECONDS);
    if (yards <= 0.0f || seconds <= 0.0f)
        return true;
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        bot[k] =
            Add(straight[0], Scale(Sub(straight[1], straight[0]),
                                   std::min(1.0f, static_cast<float>(k) * INTERVAL_SECONDS * p.bot.speed / yards)));
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (!p.measured[e] || entry.kind != Kind::FartherThan)
            continue;
        AnchorTrack(p, e, bot.data(), anchor.data());
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::CurveAnchorsStand)
            anchor.fill(anchor[0]);
#endif
        float const curved = NearestOnWalk(points, count, p.bot.speed, seconds, anchor.data());
        if (curved >= entry.range)
            continue;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::CurveNeverInside)
            return false;
#endif
        float const direct = NearestOnWalk(straight.data(), straight.size(), p.bot.speed, seconds, anchor.data());
        // A caster's circle counts whole once entered (Entry::whole): then only whether the straight order enters it
        if (entry.whole ? direct >= entry.range : direct - curved > KEPT_YARDS)
            return false;
    }
    return true;
}

// A close within's own way (VP14a): straight to its point, and no farther. The bot's places on it, ORDER_SECONDS apart
template <typename P>
void CloseTrack(PreparedAt<P> const& p, Entry const& close, P* track)
{
    P const at = PlaceAt<P>(p.bot.x, p.bot.y, p.bot.z);
    P const to = LineTo(p, close);
    float const yards = Length(to);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        track[k] = Add(at, Scale(to, std::min(1.0f, static_cast<float>(k) * p.yards / yards)));
}

// The close within of the highest rank that is broken, if its own way leaves no rank above it worse off than the pick
// does; NO_UNIT for none. Its own rank it always serves best: no direction leads straighter to the point, and every
// other order runs past it
template <typename P, typename BreakAt>
std::int8_t CloseWay(PreparedAt<P> const& p, std::size_t pick, BreakAt& breakAt)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::NoCloseWay)
        return NO_UNIT;
#endif
    std::int8_t close = NO_UNIT;
    for (std::size_t i = 0; i < p.rankStart[RANKS_MAX] && close == NO_UNIT; ++i)
    {
        Entry const& entry = p.entries[p.byRank[i]];
        if (entry.close && entry.kind == Kind::Within && entry.anchor == Anchor::Point &&
            !p.neutral[p.byRank[i]] &&  // a fleeing bot's point behind it (AS.47)
            Length(LineTo(p, entry)) > entry.range + KEPT_YARDS)
            close = static_cast<std::int8_t>(p.byRank[i]);
    }
    if (close == NO_UNIT)
        return close;
    std::array<P, INTERVALS + 1> bot;
    std::array<P, INTERVALS + 1> anchor;
    CloseTrack(p, p.entries[close], bot.data());
    for (std::size_t r = 0; r < p.entries[close].rank; ++r)
    {
        if (p.rankStart[r] == p.rankStart[r + 1])
            continue;
        float best = breakAt(OptionOf(pick, 0), r);
        for (std::size_t s = 1; s < STOPS && pick != STANDING; ++s)
            best = std::min(best, breakAt(OptionOf(pick, s), r));
        float own = 0.0f;
        for (std::size_t i = p.rankStart[r]; i < p.rankStart[r + 1]; ++i)
        {
            if (p.neutral[p.byRank[i]])
                continue;
            AnchorTrack(p, p.byRank[i], bot.data(), anchor.data());
            own += Break(p.entries[p.byRank[i]], anchor.data(), bot.data());
        }
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::CloseWayFirst)
            continue;
#endif
        if (own > best + Tolerance(best))
            return NO_UNIT;
    }
    return close;
}

#ifdef STEERING_RULES_MUTANTS
struct MutantWorld
{
    Bot bot;
    std::array<Unit, UNITS_MAX> units{};
    std::size_t unitCount = 0;
    bool has = false;
};

inline MutantWorld mutantLastWorld;

// The wrong report: an entry's depth in the previous step's world
template <typename P>
float DepthInLastWorld(Entry const& entry, float depth)
{
    MutantWorld const& last = mutantLastWorld;
    if (!last.has)
        return depth;
    P at = PlaceAt<P>(entry.x, entry.y, entry.z);
    if (entry.anchor != Anchor::Point)
    {
        std::size_t u = 0;
        while (u < last.unitCount && last.units[u].id != entry.unitId)
            ++u;
        if (u == last.unitCount)
            return depth;
        at = PlaceAt<P>(last.units[u].x, last.units[u].y, last.units[u].z);
    }
    return DepthAt(entry, InSpan(entry, Sub(at, PlaceAt<P>(last.bot.x, last.bot.y, last.bot.z))));
}
#endif

// One arc (§6, point 7): the bot walks `runUp` yards of floor from its place, takes off and flies on the same line at
// its speed
struct ArcAsk
{
    float angle = 0.0f;
    float runUp = 0.0f;
    TakeOff takeOff = TakeOff::RunOff;
    float fall = JUMP_FALL_SHARE;  // the damage it may cost, as a share of the current health
    std::uint64_t goalId = 0;      // the unit to whose floor the landing must lead; 0: the map's main floor
};

enum class LandingFloor : std::uint8_t
{
    None,
    Apart,  // no walk leads from it to the floor asked for
    Joined
};

struct ArcAnswer
{
    bool lands = false;  // on floor or water, level with its polygon
    LandingFloor floor = LandingFloor::None;
    bool wall = false;     // a wall stopped it
    float seconds = 0.0f;  // from the order to the landing, the run-up included
    float damage = 0.0f;   // as a share of the current health
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// The one jump of a direction, and what the choice looks at
struct Leap
{
    bool counts = false;
    std::uint8_t candidate = NO_DIRECTION;
    TakeOff takeOff = TakeOff::RunOff;
    float runUp = 0.0f;
    float runUpZ = 0.0f;  // the take-off's height
    ArcAnswer arc;
};

// The bot's places at the ends of the horizon's intervals on a jump: evenly to the landing, then standing there
inline void JumpTrack(Bot const& bot, ArcAnswer const& arc, Point* track)
{
    Point const from{bot.x, bot.y};
    Point const way = Sub(Point{arc.x, arc.y}, from);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
    {
        float const now = static_cast<float>(k) * INTERVAL_SECONDS;
        track[k] = now < arc.seconds ? Add(from, Scale(way, now / arc.seconds)) : Point{arc.x, arc.y};
    }
}

// How many intervals a jump touches
inline std::size_t JumpIntervals(ArcAnswer const& arc)
{
    std::size_t intervals = 1;
    while (intervals < INTERVALS && static_cast<float>(intervals) * INTERVAL_SECONDS < arc.seconds)
        ++intervals;
    return intervals;
}

// An anchor's place relative to the bot at the end of a jump's k-th interval. The last ends at the landing: an anchor
// that moves is not where it will be at the interval's end
inline Point JumpGap(ArcAnswer const& arc, Point const* anchor, Point const* bot, std::size_t k)
{
    float const share = arc.seconds / INTERVAL_SECONDS - static_cast<float>(k - 1);
    if (share >= 1.0f)
        return Sub(anchor[k], bot[k]);
    return Sub(Add(anchor[k - 1], Scale(Sub(anchor[k], anchor[k - 1]), share)), bot[k]);
}

// One rank's break of a bot that stands at a place now. What is neutral stays as it is where the bot is (AS.47)
inline float StandingBreak(Prepared const& p, Point at, std::size_t rank)
{
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    bot.fill(at);
    float sum = 0.0f;
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        std::size_t const e = p.byRank[i];
        if (p.neutral[e])
            continue;
        AnchorTrack(p, e, bot.data(), anchor.data());
        sum += Break(p.entries[e], anchor.data(), bot.data());
    }
    return sum;
}

// A jump's own entries: the list, and the layer's keep-outs made anew with each creature's height measured along the
// jump, one that walks as far around it as it gets in the horizon. One on a lower floor is outside its band while the
// bot is up here, so the step's list has none for it. Its sight from the landing nobody knows: it is taken as given
inline void PrepareJump(Input const& in, Prepared const& p, Leap const& leap, Prepared& own)
{
    own = p;
    Point const dir = Direction(DirectionOf(leap.candidate));
    std::array<Point, 3> const way{Point{p.bot.x, p.bot.y}, Add(Point{p.bot.x, p.bot.y}, Scale(dir, leap.runUp)),
                                   Point{leap.arc.x, leap.arc.y}};
    std::array<float, 3> const heights{p.bot.z, leap.runUpZ, leap.arc.z};
    std::array<Unit, UNITS_MAX> units;
    for (std::size_t u = 0; u < p.unitCount; ++u)
    {
        Unit& unit = units[u];
        unit = p.units[u];
        unit.inSight = true;
        float const walks = Length(Velocity(unit)) * HORIZON_SECONDS;
        unit.heightToBot = HeightToWay(Point{unit.x, unit.y}, unit.z,
                                       unit.aggroReach + AGGRO_MARGIN_YARDS + std::max(0.0f, p.bot.petYards) + walks,
                                       way.data(), heights.data(), way.size());
    }
    own.entryCount =
        p.listCount + AddDefaults(units.data(), p.unitCount, own.entries.data(), p.listCount, in.defaultRank,
                                  p.bot.petYards, p.flees, own.entries.data() + p.listCount, ENTRIES_MAX - p.listCount);
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::JumpBlindBelow)
    {
        own.entries = p.entries;
        own.entryCount = p.entryCount;
    }
    if (mutant == Mutant::JumpSeesTrail)
    {
        own.bot.x = leap.arc.x;
        own.bot.y = leap.arc.y;
        PrepareFilter(own);
        Group(own);
        own.bot = p.bot;
        return;
    }
#endif
    Group(own);
}

// A jump's breaks by rank: what standing at the landing breaks, and what the flight goes into on the way there. A
// within counts nothing on the way: flying past a place is not being there. A caster's circle counts whole once entered
inline RankBreaks JumpBreaks(Prepared const& own, Leap const& leap)
{
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    JumpTrack(own.bot, leap.arc, bot.data());
    std::size_t const intervals = std::min(
        JumpIntervals(leap.arc), own.flees && STEERING_JUMP_WRONG(JumpFirstSecond) ? FLEE_INTERVALS : INTERVALS);
    RankBreaks breaks{};
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
    {
        breaks[r] = StandingBreak(own, {leap.arc.x, leap.arc.y}, r);
        for (std::size_t i = own.rankStart[r]; i < own.rankStart[r + 1]; ++i)
        {
            Entry entry = own.entries[own.byRank[i]];
            if ((entry.kind != Kind::FartherThan && !STEERING_JUMP_WRONG(JumpPassingBy)) ||
                STEERING_JUMP_WRONG(JumpFreeWay))
                continue;
            entry.whole = entry.whole && !STEERING_JUMP_WRONG(JumpClipsCaster);
            AnchorTrack(own, own.byRank[i], bot.data(), anchor.data());
            float sum = 0.0f;
            for (std::size_t k = 1; k <= intervals; ++k)
                sum += Term(entry, Sub(anchor[k - 1], bot[k - 1]), JumpGap(leap.arc, anchor.data(), bot.data(), k));
            breaks[r] += entry.whole && sum > 0.0f ? entry.range : sum / static_cast<float>(intervals);
        }
    }
    return breaks;
}

// The decided walk's breaks by rank in the same time: the least of its places on the way, and at a rank that it keeps,
// or that holds a keep-out, of its best stop as the walks are compared by
template <typename BreakAt>
RankBreaks WalkBreaks(Prepared const& p, std::size_t candidate, float seconds, BreakAt& breakAt)
{
    Point const velocity = Scale(Direction(DirectionOf(candidate)), p.bot.speed);
    auto const at = [&](float time) { return Add(Point{p.bot.x, p.bot.y}, Scale(velocity, time)); };
    RankBreaks breaks{};
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
    {
        if (p.rankStart[r] == p.rankStart[r + 1])
            continue;
        breaks[r] = StandingBreak(p, at(seconds), r);
        for (std::size_t k = 1; k <= INTERVALS && static_cast<float>(k) * INTERVAL_SECONDS < seconds; ++k)
            breaks[r] = std::min(breaks[r], StandingBreak(p, at(static_cast<float>(k) * INTERVAL_SECONDS), r));
        float best = breakAt(OptionOf(candidate, 0), r);
        for (std::size_t s = 1; s < STOPS; ++s)
            best = std::min(best, breakAt(OptionOf(candidate, s), r));
        if ((best <= KEPT_YARDS || p.keepOutRank[r]) && !STEERING_JUMP_WRONG(JumpForgetsWalk))
            breaks[r] = std::min(breaks[r], best);
    }
    return breaks;
}

// Whether a jump is worth more than the walk, or without one than standing where the bot is, rank by rank from the
// highest. A rank that standing keeps has no price. Against standing no rank above the deciding one may be worse at
// all: tolerances do not chain, and the bot would jump round a ring of places for ever
inline bool JumpBetter(RankBreaks const& jump, RankBreaks const& standing, RankBreaks const* walk = nullptr,
                       float cost = 0.0f)
{
    RankBreaks const& other = walk ? *walk : standing;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
    {
        float const tolerance = Tolerance(jump[r]);
        if (other[r] > jump[r] + (standing[r] <= KEPT_YARDS ? tolerance : std::max(tolerance, cost)))
            return true;
        if (jump[r] > other[r] + (walk || STEERING_JUMP_WRONG(JumpTolerant) ? Tolerance(other[r]) : KEPT_YARDS))
            return false;
    }
    return false;
}

// Whether a jump goes back to where the last one came from with nothing new at either place. The walks between two
// jumps may give up a tolerance each, and the bot would go round for ever
inline bool GoesBack(LastJump const& last, Prepared const& own, Leap const& leap)
{
    if (!last.known || Length(Sub(Point{leap.arc.x, leap.arc.y}, last.from)) > JUMP_RETURN_YARDS)
        return false;
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
        if (std::fabs(StandingBreak(own, last.from, r) - last.atFrom[r]) > JUMP_NEWS_YARDS ||
            std::fabs(StandingBreak(own, last.to, r) - last.atTo[r]) > JUMP_NEWS_YARDS)
            return false;
    return true;
}

// How far a place is from a flight's homes, summed over them: what grows along a direction that gains (PrepareFilter)
inline float HomeYards(Prepared const& p, Point at)
{
    float sum = 0.0f;
    for (std::size_t e = 0; e < p.listCount; ++e)
        if (p.entries[e].kind == Kind::AwayFrom)
            sum += Length(Sub(at, Point{p.entries[e].x, p.entries[e].y}));
    return sum;
}

// Whether the homes stand differently than when a flight's farthest landing was noted
inline bool HomesMoved(Fled const& fled, Prepared const& p)
{
    return std::fabs(HomeYards(p, fled.at) - fled.homes) > JUMP_NEWS_YARDS;
}

// Whether a cornered flight's jump leads no farther than its jumps have led it already. Its walks lead back from the
// corner, for none gains there, and it would hop into it again for ever
inline bool FleesOnSpot(Fled const& fled, Prepared const& p, Leap const& leap)
{
    return fled.known && !HomesMoved(fled, p) &&
           HomeYards(p, {leap.arc.x, leap.arc.y}) <= HomeYards(p, fled.at) + JUMP_FLED_YARDS;
}

// The share of the current health a landing may cost: the largest a flight's homes state, else what the highest entry
// states that states one (the least of several at its rank)
inline float FallLimit(Prepared const& p)
{
    float limit = -1.0f;
    std::uint8_t rank = NO_RANK;
    for (std::size_t e = 0; e < p.listCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (entry.fall < 0.0f || (p.flees && entry.kind != Kind::AwayFrom))
            continue;
        if (p.flees)
            limit = std::max(limit, entry.fall);
        else if (entry.rank < rank)
        {
            rank = entry.rank;
            limit = entry.fall;
        }
        else if (entry.rank == rank)
            limit = std::min(limit, entry.fall);
    }
    return limit < 0.0f ? JUMP_FALL_SHARE : limit;
}

// The unit whose floor a landing must lead to: that of the highest within broken now that is anchored on a unit or
// beside one; 0 without such, and for a flight: the map's main floor
inline std::uint64_t FloorGoal(Prepared const& p)
{
    for (std::size_t i = 0; i < p.rankStart[RANKS_MAX] && !p.flees; ++i)
    {
        std::size_t const e = p.byRank[i];
        Entry const& entry = p.entries[e];
        if (entry.kind != Kind::Within || entry.anchor == Anchor::Point || p.neutral[e])
            continue;
        Unit const& unit = UnitOfEntry(p, e);
        Point const at = Add(Point{unit.x, unit.y}, entry.anchor == Anchor::Offset ? p.offsets[e] : Point{});
        if (Depth(entry, Length(Sub(at, Point{p.bot.x, p.bot.y}))) > KEPT_YARDS)
            return unit.id;
    }
    return 0;
}

// The jump of one cut direction (§6, point 7): a run-off and a jump at the end of the floor found, and where a wall
// stopped that jump, one from JUMP_BACK_YARDS before. All fly the same line at the same speed, so the first to land can
// still walk to where the others would; one that lands higher goes before it, for up there it cannot
template <typename ArcTest>
Leap LeapOf(Prepared const& p, std::size_t candidate, GroundAnswer const& floor, float fall, std::uint64_t goalId,
            ArcTest& arc, Output& out)
{
    float const found = std::clamp(floor.reached, 0.0f, p.yards);
    std::array<Leap, JUMP_ARCS> leaps{};
    auto const fly = [&](std::size_t i, TakeOff takeOff, float runUp)
    {
        Leap& leap = leaps[i];
        leap.candidate = static_cast<std::uint8_t>(candidate);
        leap.takeOff = takeOff;
        leap.runUp = runUp;
        leap.runUpZ = found > 0.0f ? p.bot.z + (floor.endZ - p.bot.z) * runUp / found : p.bot.z;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::JumpUnasked)
        {
            Point const end = Add(Point{p.bot.x, p.bot.y}, Scale(Direction(DirectionOf(candidate)), runUp + 5.8f));
            leap.arc = {true, LandingFloor::Joined, false, (runUp + 5.8f) / p.bot.speed, 0.0f, end.x, end.y, p.bot.z};
            leap.counts = true;
            return;
        }
#endif
        leap.arc = arc(ArcAsk{AngleOf(candidate), runUp, takeOff, fall, goalId});
        ++out.flown;
        leap.counts = leap.arc.lands && (leap.arc.floor == LandingFloor::Joined || STEERING_JUMP_WRONG(JumpIntoPit)) &&
                      (leap.arc.damage <= fall || STEERING_JUMP_WRONG(JumpAnyDamage)) && leap.arc.seconds > 0.0f &&
                      (leap.arc.seconds <= JUMP_SECONDS_MAX || STEERING_JUMP_WRONG(JumpLate));
    };
    ++out.arcs;
    fly(0, TakeOff::RunOff, found);
    fly(1, TakeOff::Jump, found);
    if (leaps[1].arc.wall && found > 0.0f)
        fly(2, TakeOff::Jump, std::max(0.0f, found - JUMP_BACK_YARDS));
    Leap best;
    for (Leap const& leap : leaps)
    {
        if (!leap.counts)
            continue;
        float const higher = best.counts && !STEERING_JUMP_WRONG(JumpIntoTrench) ? leap.arc.z - best.arc.z : 0.0f;
        bool const sooner = leap.arc.seconds != best.arc.seconds ? leap.arc.seconds < best.arc.seconds
                                                                 : leap.arc.damage < best.arc.damage;
        if (!best.counts || higher > JUMP_HIGHER_YARDS || (higher >= -JUMP_HIGHER_YARDS && sooner))
            best = leap;
    }
    return best;
}

// Whether a jump takes the place of the walk's answer `d` (§6, point 7): the cut directions in the order they were
// picked, the first whose jump counts and is worth it. A flight whose answer does not gain takes any that counts, so it
// asks its three and takes the best, and so does one without a way, over every cut direction
template <typename ArcTest, typename BreakAt>
Leap Leaps(Input const& in, Prepared const& p, Decision const& d, bool noWay,
           std::array<std::uint8_t, DIRECTIONS> const& cuts, std::size_t cutCount,
           std::array<GroundAnswer, CANDIDATES> const& floors, ArcTest& arc, BreakAt& breakAt, Output& out)
{
    float const fall = FallLimit(p);
    std::uint64_t const goalId = FloorGoal(p);
    bool const walks = d.move == Move::Go;
    bool const chooses = p.flees && !(walks && p.gains[d.candidate]);
    RankBreaks standing{};
    for (std::size_t r = 0; r < RANKS_MAX; ++r)
        standing[r] = StandingBreak(p, {p.bot.x, p.bot.y}, r);
#ifdef STEERING_RULES_MUTANTS
    for (std::size_t e = 0; e < p.entryCount && mutant == Mutant::JumpStandCharged; ++e)
        if (p.measured[e] && p.entries[e].kind == Kind::FartherThan)
        {
            std::array<Point, INTERVALS + 1> bot;
            std::array<Point, INTERVALS + 1> anchor;
            bot.fill({p.bot.x, p.bot.y});
            AnchorTrack(p, e, bot.data(), anchor.data());
            standing[p.entries[e].rank] += Term(p.entries[e], Sub(anchor[0], bot[0]), Sub(anchor[1], bot[1]));
        }
#endif

    std::array<Leap, DIRECTIONS> found{};
    std::array<RankBreaks, DIRECTIONS> breaks{};
    std::size_t count = 0;
    Prepared own;
    std::size_t const most = noWay || STEERING_JUMP_WRONG(JumpAsksAll) ? DIRECTIONS : JUMP_DIRECTIONS_MAX;
    for (std::size_t i = 0; i < cutCount && out.arcs < most; ++i)
    {
        std::size_t const c = cuts[i];
        if (!noWay && p.flees && !p.gains[c] && !STEERING_JUMP_WRONG(JumpAgainstFilter))
            continue;
        Leap const leap = LeapOf(p, c, floors[c], fall, goalId, arc, out);
        // One that does not gain is had once in a flight: more than once is a hop between two rocks
        if (!leap.counts || (p.flees && !p.gains[c] && in.memory.leapt && !STEERING_JUMP_WRONG(JumpLeapsAgain)))
            continue;
        if (chooses && p.gains[c] && FleesOnSpot(in.memory.fled, p, leap) && !STEERING_JUMP_WRONG(JumpFleesOnSpot))
            continue;
        PrepareJump(in, p, leap, own);
        RankBreaks const jump = JumpBreaks(own, leap);
        if (chooses)
        {
            found[count] = leap;
            breaks[count++] = jump;
            continue;
        }
        bool worth = p.flees || (JumpBetter(jump, standing) &&
                                 (!GoesBack(in.memory.jumped, own, leap) || STEERING_JUMP_WRONG(JumpGoesBack)));
        if (worth && walks)
        {
            RankBreaks const walk = WalkBreaks(p, d.candidate, leap.arc.seconds, breakAt);
            worth = JumpBetter(jump, standing, &walk,
                               STEERING_JUMP_WRONG(JumpNoPrice)
                                   ? 0.0f
                                   : JUMP_COST_YARDS * (1.0f + (fall > 0.0f ? leap.arc.damage / fall : 0.0f)));
        }
        if (worth)
            return leap;
    }
    if (!count)
        return {};
    if (STEERING_JUMP_WRONG(JumpFirstAsked))
        return found[0];

    // Those that gain, or all where none does; the ranks; the least damage; the smallest turn
    std::array<std::uint8_t, DIRECTIONS> left{};
    std::size_t leftCount = 0;
    bool const gaining =
        std::any_of(found.begin(), found.begin() + count, [&](Leap const& leap) { return p.gains[leap.candidate]; });
    for (std::size_t i = 0; i < count; ++i)
        if (p.gains[found[i].candidate] == gaining)
            left[leftCount++] = static_cast<std::uint8_t>(i);
    auto const keep = [&](auto const& value, float tolerance)
    {
        float best = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < leftCount; ++i)
            best = std::min(best, value(left[i]));
        float const limit = best + (tolerance < 0.0f ? Tolerance(best) : tolerance);
        std::size_t kept = 0;
        for (std::size_t i = 0; i < leftCount; ++i)
            if (value(left[i]) <= limit)
                left[kept++] = left[i];
        leftCount = kept;
    };
    for (std::size_t r = 0; r < RANKS_MAX && leftCount > 1; ++r)
        keep([&](std::size_t i) { return breaks[i][r]; }, -1.0f);
    keep([&](std::size_t i) { return found[i].arc.damage; }, 0.0f);
    float const from = in.memory.lastDirection != NO_DIRECTION ? AngleOf(in.memory.lastDirection) : in.bot.facing;
    keep([&](std::size_t i) { return std::fabs(std::remainder(AngleOf(found[i].candidate) - from, TWO_PI)); }, 1e-5f);
    std::size_t best = left[0];
    for (std::size_t i = 1; i < leftCount; ++i)
        if (found[left[i]].candidate < found[best].candidate)
            best = left[i];
    return found[best];
}

// The bearing of a way in water; one straight up or down has none and keeps the facing
inline float BearingOf(Point3 const& way, float facing)
{
    if (Length(Level(way)) <= REACH_SLACK_YARDS)
        return facing;
    return std::fmod(std::atan2(way.y, way.x) + TWO_PI, TWO_PI);
}

// One step's decision, report and memory (§6, §9). `ground(angle, yards)` returns a GroundAnswer; it is asked in the
// order of preference, only for what is about to be ordered, until one passes; a
// commitment asks once more (Output::looked), a fleeing bot near a fresh creature once more per direction (fleeLooks).
// `arc(ArcAsk)` returns an ArcAnswer; it is asked only where Input::jumps offers jumps and the ground cut a direction.
// In water (P is Point3) `ground(from, to)` answers for the straight line between two places, and nothing jumps
template <typename P, typename GroundTest, typename ArcTest>
OutputAt<P> DecideIn(Input const& in, GroundTest&& ground, [[maybe_unused]] ArcTest&& arc)
{
    OutputAt<P> out;
    std::uint32_t now = in.nowMs;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::ReadsTime)
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
#endif
    if (!in.entryCount)
        return out;
    PreparedAt<P>& p = out.prepared;
    Prepare(in, p);
    P const place = PlaceAt<P>(p.bot.x, p.bot.y, p.bot.z);
    Point3 const here{p.bot.x, p.bot.y, p.bot.z};
    // The ground along a candidate, and how far it must reach: in water the ceiling may end a move that rises
    auto const askAlong = [&](std::size_t candidate, float yards) -> GroundAnswer
    {
        if constexpr (IN_SPACE<P>)
            return ground(place, Add(place, StepAlong(p, candidate, yards)));
        else
            return ground(AngleOf(candidate), yards);
    };
    auto const reachOf = [&]([[maybe_unused]] std::size_t candidate, float yards)
    {
        if constexpr (IN_SPACE<P>)
            return Length(StepAlong(p, candidate, yards));
        else
            return yards;
    };

    // A candidate's breaks at a rank, for all its stops at once, computed when an option of it first needs them
    std::array<std::array<std::array<float, STOPS>, RANKS_MAX>, CANDIDATES> cache;
    static_assert(RANKS_MAX <= 32, "a computed rank is a bit of its candidate's word");
    std::array<std::uint32_t, CANDIDATES> cached{};
    auto breakAt = [&](Option option, std::size_t rank)
    {
        std::size_t const candidate = CandidateOf(option);
        std::uint32_t const bit = 1u << rank;
        if (!(cached[candidate] & bit))
        {
            StopBreaks(p, candidate, rank, cache[candidate][rank].data());
            cached[candidate] |= bit;
            ++out.measured;
        }
        return cache[candidate][rank][StopOf(option)];
    };

    std::array<bool, CANDIDATES> refused{};
    std::array<bool, CANDIDATES> passed{};
    std::array<GroundAnswer, CANDIDATES> answers{};
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::GroundPerCandidate && p.canMove)
        for (std::size_t c = 0; c < p.candidates; ++c)
        {
            answers[c] = askAlong(c, p.yards);
            ++out.groundTests;
            passed[c] = Passes(answers[c], reachOf(c, p.yards));
            refused[c] = !passed[c];
        }
#endif
    // At the surface no direction that rises is one: a move along it that never goes would be standing by another name.
    // Nothing cut them, so they are not in Output::refused
    if constexpr (IN_SPACE<P>)
        for (std::size_t c = 0; c < p.candidates && p.ceiling - p.bot.z < SURFACE_ROOM_YARDS; ++c)
            refused[c] = refused[c] || (DirectionIn<P>(c).z > 0.0f && !STEERING_WATER_WRONG(WaterHoldsUp));
    std::size_t pick = STANDING;
    bool pushed = false;
    bool noGround = false;
    bool noWay = false;
    OptionSet set{};
    // The directions the ground cut short, in the order they were picked, one the hold picked first
    [[maybe_unused]] std::array<std::uint8_t, DIRECTIONS> cuts{};
    [[maybe_unused]] std::size_t cutCount = 0;
    // A fleeing bot's keep-outs are judged over a second of the move, the ground only over the order's stretch: a
    // heading into a wall looks like a way past a creature, and the bot runs into the pocket between the two, from
    // which every way that leads away enters the creature (AV6a). So while some heading enters a fresh creature, the
    // ground must last as long as the judgement, unless it lasts so long on none
    float const fleeSecond = p.bot.speed * static_cast<float>(FLEE_INTERVALS) * INTERVAL_SECONDS;
    std::size_t const fresh = std::min<std::size_t>(in.defaultRank, RANKS_MAX - 1);
    bool fleeLook = false;
    for (std::size_t c = 0; c < p.candidates && !fleeLook && p.flees && p.canMove && p.keepOutRank[fresh]; ++c)
        fleeLook = (!IN_SPACE<P> || !refused[c]) && breakAt(OptionOf(c, 0), fresh) > KEPT_YARDS;
#ifdef STEERING_RULES_MUTANTS
    fleeLook = fleeLook && mutant != Mutant::FleeIntoWall;
#endif
    // The commitment (AV.13): no flight keeps a heading so, and a bot that stood has none
    bool commit = in.commitMs && p.canMove && !p.flees && in.memory.lastDirection != NO_DIRECTION &&
                  now - in.memory.headedAtMs < in.commitMs;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::CommitNoEnd || mutant == Mutant::CommitInFlight)
        commit = in.commitMs && p.canMove && in.memory.lastDirection != NO_DIRECTION &&
                 (mutant == Mutant::CommitNoEnd ? !p.flees : now - in.memory.headedAtMs < in.commitMs);
#endif
    for (;;)
    {
        std::size_t count = 0;
        if (p.canMove)
        {
            // A fleeing bot (AS.40): the candidates that gain on the filter, or every one where the ground left none
            bool gaining = false;
            for (std::size_t c = 0; c < p.candidates && !gaining; ++c)
                gaining = p.gains[c] && !refused[c];
            DirectionSet open;
            for (std::size_t c = 0; c < p.candidates; ++c)
                if (!refused[c] && (!gaining || p.gains[c]))
                    open.Add(c);
            DirectionSet const lasting = open.Without(out.endsSoon);
            if (lasting.Any())
                open = lasting;
            for (std::size_t c = 0; c < p.candidates; ++c)
                if (open.Has(c))
                    for (std::size_t s = 0; s < STOPS; ++s)
                        set[count++] = OptionOf(c, s);
        }
        // Standing is no option for a fleeing bot (AS.39)
        bool standing = !p.flees;
#ifdef STEERING_RULES_MUTANTS
        standing = standing || mutant == Mutant::StandingWinsTie;
#endif
        if (standing)
            set[count++] = STANDING_OPTION;
        if (!count)
        {
            noWay = p.canMove;
            pick = STANDING;
            break;
        }
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::AwayAboveKeepOuts && p.flees)
            count =
                Keep(set, count, [&](Option o)
                     { return -Dot(Level(DirectionIn<P>(CandidateOf(o))), p.away) * p.bot.speed * HORIZON_SECONDS; });
#endif
        OptionSet const start = set;
        std::size_t const startCount = count;
        count = Narrow(p, set, count, breakAt, pushed);
        std::uint8_t const last = in.memory.lastDirection;
        pick = Tie<P>(set, count, last, in.bot.facing);
        bool hold = pick != STANDING && last != NO_DIRECTION && pick != last && !refused[last];
#ifdef STEERING_RULES_MUTANTS
        hold = hold && mutant != Mutant::TiesByOrder;
#endif
        hold = hold && Holds(p, start, startCount, last, breakAt);
        if (hold)
            pick = last;
        // Asked of what the ranks want, before a kept heading takes the bot past the place once more
        out.rests = pick != STANDING && !p.flees && !STEERING_WATER_WRONG(SwingsOn) &&
                    GoesToAndFro(in.memory, here, pick) && Holds(p, start, startCount, STANDING, breakAt);
        if (out.rests)
            pick = STANDING;
        bool turns = pick != STANDING;
#ifdef STEERING_RULES_MUTANTS
        turns = turns || mutant == Mutant::CommitOverStanding;
#endif
        if (commit && turns && !refused[last] && (pick == STANDING || TurnsFar<P>(last, pick)))
        {
            // Asked once a step: what ends it ends it for every turn of the step
            commit = !HeadingMeets(p, last, in.dangerRank);
            if (commit)
            {
                float const ahead = p.bot.speed * std::min(COMMIT_LOOK_SECONDS, p.moveSeconds);
                commit = Passes(askAlong(last, ahead), reachOf(last, ahead));
                out.looked = true;
                ++out.groundTests;
#ifdef STEERING_RULES_MUTANTS
                commit = commit || mutant == Mutant::CommitIntoWall;
#endif
                // As short as the order's own stretch: the direction is refused
                if (!commit && ahead <= p.yards)
                {
                    refused[last] = true;
                    ++out.refused;
                    continue;
                }
            }
            if (commit)
            {
                pick = last;
                out.committed = true;
            }
        }
        if (pick == STANDING || passed[pick])
            break;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::NoGround)
        {
            P const end = Add(place, StepAlong(p, pick, p.yards));
            answers[pick] = GroundAnswer{Ground::Floor, p.yards, end.x, end.y, 0.0f};
            break;
        }
#endif
        if (out.groundTests >= p.candidates + (out.looked ? 1 : 0) + out.fleeLooks)
        {
            noWay = p.flees;
            pick = STANDING;
            break;
        }
        if (fleeLook && !out.endsSoon.Has(pick))
        {
            ++out.fleeLooks;
            ++out.groundTests;
            if (!Passes(askAlong(pick, fleeSecond), reachOf(pick, fleeSecond)))
            {
                out.endsSoon.Add(pick);
                continue;
            }
        }
        answers[pick] = askAlong(pick, p.yards);
        ++out.groundTests;
        if (answers[pick].status == Ground::NoFloor)
        {
            noGround = true;
            pick = STANDING;
            break;
        }
        if (Passes(answers[pick], reachOf(pick, p.yards)))
            break;
        if constexpr (!IN_SPACE<P>)
        {
#ifdef STEERING_RULES_MUTANTS
            if (mutant == Mutant::JumpOpensWay && in.jumps == Jumps::Any && answers[pick].status == Ground::Floor &&
                arc(ArcAsk{AngleOf(pick), answers[pick].reached, TakeOff::Jump}).lands)
                break;
#endif
            if (answers[pick].status == Ground::Floor && cutCount < cuts.size())
            {
                cuts[cutCount++] = static_cast<std::uint8_t>(pick);
                if (hold)
                    std::rotate(cuts.begin(), cuts.begin() + cutCount - 1, cuts.begin() + cutCount);
            }
        }
        refused[pick] = true;
        ++out.refused;
    }
    if constexpr (IN_SPACE<P>)
        for (std::size_t c = 0; c < p.candidates; ++c)
            if (refused[c])
                out.closed.Add(c);

    Decision& d = out.decision;
    std::int8_t close = NO_UNIT;
    // A fleeing bot goes it too (WP63: the next point of its way round), also where no direction has its whole stretch:
    // one test more. The look along a kept heading is none of the directions' tests
    if (p.canMove && !noGround && (p.flees || out.groundTests < p.candidates + (out.looked ? 1 : 0)))
        close = CloseWay(p, pick, breakAt);
    if (close != NO_UNIT)
    {
        P const to = LineTo(p, p.entries[close]);
        float const angle = std::fmod(std::atan2(to.y, to.x) + TWO_PI, TWO_PI);
        // With a way under the move the stretch is as long as the line to the way's point, but for float noise
        bool const last = Length(to) < p.yards + KEPT_YARDS;
        float const yards = last ? Length(to) : p.yards;
        GroundAnswer answer;
        if constexpr (IN_SPACE<P>)
            answer = ground(place, Add(place, Scale(to, yards / Length(to))));
        else
            answer = ground(angle, yards);
        ++out.groundTests;
        // The floor's edge may cut the end of the last stretch short
        if (Passes(answer, last ? yards - RANK_TOLERANCE_YARDS : yards) && answer.reached > REACH_SLACK_YARDS)
        {
            d.move = Move::Go;
            if constexpr (IN_SPACE<P>)
            {
                d.candidate = static_cast<std::uint8_t>(NearestInSpace(to));
                d.angle = BearingOf(to, in.bot.facing);
            }
            else
            {
                d.candidate = static_cast<std::uint8_t>(NearestDirection(angle));
                d.angle = angle;
            }
            d.yards = std::min(yards, answer.reached);
            d.endX = answer.endX;
            d.endY = answer.endY;
            d.endZ = answer.endZ;
            d.last = last;
            noWay = false;
        }
        else
            close = NO_UNIT;
    }
    if (!p.canMove || noGround || noWay)
        d.move = Move::None;
    else if (pick == STANDING && close == NO_UNIT)
        d.move = Move::Stand;
    else if (close == NO_UNIT)
    {
        d.move = Move::Go;
        d.candidate = static_cast<std::uint8_t>(pick);
        if constexpr (IN_SPACE<P>)
            d.angle = BearingOf(DirectionIn<P>(pick), in.bot.facing);
        else
            d.angle = AngleOf(pick);
        d.yards = reachOf(pick, p.yards);
        d.endX = answers[pick].endX;
        d.endY = answers[pick].endY;
        d.endZ = answers[pick].endZ;
#ifdef STEERING_RULES_MUTANTS
        if constexpr (IN_SPACE<P>)
            if (mutant == Mutant::WaterUnclamped)
                d.endZ = place.z + p.yards * DirectionIn<P>(pick).z;
#endif
    }

    // A jump in the answer's place (§6, point 7). A way's jumps are its links, and a heading that is kept goes on
    Leap leap;
    if constexpr (!IN_SPACE<P>)
    {
#ifdef STEERING_RULES_MUTANTS
        for (std::size_t c = 0; c < DIRECTIONS && mutant == Mutant::JumpForLooks && in.jumps == Jumps::Any && p.canMove;
             ++c)
            if (!refused[c] && !passed[c] && c != pick && cutCount < cuts.size())
            {
                answers[c] = ground(AngleOf(c), p.yards);
                if (answers[c].status == Ground::Floor && !Passes(answers[c], p.yards))
                    cuts[cutCount++] = static_cast<std::uint8_t>(c);
            }
#endif
        if (cutCount &&
            (in.jumps == Jumps::Any || (in.jumps == Jumps::NoWay && noWay) || STEERING_JUMP_WRONG(JumpAnywhere)) &&
            !(noWay && STEERING_JUMP_WRONG(NoWayUnasked)) && !noGround && !p.way && close == NO_UNIT &&
            (!out.committed || STEERING_JUMP_WRONG(JumpBreaksHeading)))
            leap = Leaps(in, p, d, noWay, cuts, cutCount, answers, arc, breakAt, out);
        if (leap.counts)
        {
            d = Decision{};
            d.move = Move::Jump;
            d.candidate = leap.candidate;
            d.angle = AngleOf(leap.candidate);
            d.yards = leap.runUp;
            d.endX = leap.arc.x;
            d.endY = leap.arc.y;
            d.endZ = leap.arc.z;
            d.takeOff = leap.takeOff;
            d.seconds = leap.arc.seconds;
            d.damage = leap.arc.damage;
            noWay = false;
        }
    }

    // The report (§9), from the world handed in and the decided movement
    std::array<P, INTERVALS + 1> bot;
    std::array<P, INTERVALS + 1> anchor;
    BotTrack(p.bot, pick, bot.data(), INTERVALS, p.moveSeconds, p.ceiling);
    if (close != NO_UNIT)
        CloseTrack(p, p.entries[close], bot.data());
    if constexpr (!IN_SPACE<P>)
        if (leap.counts)
            JumpTrack(p.bot, leap.arc, bot.data());
    std::array<float, ENTRIES_MAX> depthNow{};
    bool held = true;
    bool anyBroken = false;
    std::uint8_t worst = 0;
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        EntryReport& r = out.report.entries[e];
        if (entry.kind != Kind::FartherThan && entry.kind != Kind::Within)
        {
            r.state = EntryState::Override;
            continue;
        }
        if (!p.measured[e])
        {
            r.state = EntryState::NoAnchor;
            continue;
        }
        AnchorTrack(p, e, bot.data(), anchor.data());
        float depth = DepthAt(entry, InSpan(entry, Sub(anchor[0], bot[0])));
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::LastWorld)
            depth = DepthInLastWorld<P>(entry, depth);
        if constexpr (IN_SPACE<P>)
            if (mutant == Mutant::WaterReportFlat)
                depth = Depth(entry, Length(Level(Sub(anchor[0], bot[0]))));
#endif
        depthNow[e] = depth;
        // A fresh creature the decided step enters (AS27b): the order's stretch is the track's first interval
        if (d.move == Move::Go && entry.source == DEFAULT_SOURCE && entry.kind == Kind::FartherThan &&
            entry.anchor == Anchor::Unit && out.report.enteredCount < ENTERED_MAX)
        {
            float const nearest = NearestInBand(entry, Sub(anchor[0], bot[0]), Sub(anchor[1], bot[1]));
            if (entry.range - nearest > KEPT_YARDS)
                out.report.entered[out.report.enteredCount++] =
                    Entered{entry.unitId, nearest, p.units[p.unitOf[e]].attacksFromRange};
        }
        if (depth > KEPT_YARDS)
        {
            r.state = EntryState::Broken;
            r.yards = depth;
            r.closing = DepthAt(entry, InSpan(entry, Sub(anchor[1], bot[1]))) < depth;
            if (!anyBroken || entry.rank < worst)
                worst = entry.rank;
            anyBroken = true;
        }
        else
            for (std::size_t k = 1; k <= INTERVALS; ++k)
            {
                P a = InSpan(entry, Sub(anchor[k - 1], bot[k - 1]));
                P b = InSpan(entry, Sub(anchor[k], bot[k]));
                bool const within = entry.kind == Kind::Within;
                Share const part = within ? Share{} : CutToBand(entry, a, b);
                if (!part.any)
                    continue;
                float const beyond =
                    within ? std::max(Length(a), Length(b)) - entry.range : entry.range - SegmentMin(a, b);
                if (beyond <= KEPT_YARDS)
                    continue;
                // The first crossing of the range in this interval: |a + s (b - a)| = range
                P const ab = Sub(b, a);
                float const qa = Dot(ab, ab);
                float const qb = 2.0f * Dot(a, ab);
                float const qc = Dot(a, a) - entry.range * entry.range;
                float const disc = qb * qb - 4.0f * qa * qc;
                float s = 0.0f;
                if (qa > 1e-9f && disc >= 0.0f)
                    s = std::clamp((-qb + (within ? 1.0f : -1.0f) * std::sqrt(disc)) / (2.0f * qa), 0.0f, 1.0f);
                r.state = EntryState::BreaksIn;
                r.seconds = (static_cast<float>(k - 1) + (part.from + s * (part.to - part.from))) * INTERVAL_SECONDS;
                break;
            }
        held = held && r.state == EntryState::Holds;
    }
    // No step comes before a jump's landing, so it names those of the whole flight, by its own keep-outs
    LastJump jumped;
    if constexpr (!IN_SPACE<P>)
        if (leap.counts)
        {
            Prepared own;
            PrepareJump(in, p, leap, own);
            jumped = {!p.flees, {p.bot.x, p.bot.y}, {leap.arc.x, leap.arc.y}, {}, {}};
            for (std::size_t r = 0; r < RANKS_MAX; ++r)
            {
                jumped.atFrom[r] = StandingBreak(own, jumped.from, r);
                jumped.atTo[r] = StandingBreak(own, jumped.to, r);
            }
            for (std::size_t e = own.listCount; e < own.entryCount && out.report.enteredCount < ENTERED_MAX; ++e)
            {
                AnchorTrack(own, e, bot.data(), anchor.data());
                float nearest = std::numeric_limits<float>::max();
                for (std::size_t k = 1; k <= (STEERING_JUMP_WRONG(JumpPullsUnsaid) ? 1 : JumpIntervals(leap.arc)); ++k)
                    nearest = std::min(nearest, SegmentMin(Sub(anchor[k - 1], bot[k - 1]),
                                                           JumpGap(leap.arc, anchor.data(), bot.data(), k)));
                if (own.entries[e].range - nearest > KEPT_YARDS)
                    out.report.entered[out.report.enteredCount++] =
                        Entered{own.entries[e].unitId, nearest, own.units[own.unitOf[e]].attacksFromRange};
            }
        }
    float worstDepth = 0.0f;
    if (anyBroken)
        for (std::size_t e = 0; e < p.entryCount; ++e)
            if (p.measured[e] && out.report.entries[e].state == EntryState::Broken && p.entries[e].rank == worst)
                worstDepth += depthNow[e];

    // The no-progress and quiet clocks, on the time handed in (§9; invariants 8 and 11)
    Memory& m = out.memory;
    m = in.memory;
    if constexpr (IN_SPACE<P>)
        m.water = true;
    if (!m.started)
    {
        m.started = true;
        m.pushedAtMs = now;
    }
    if (pushed)
        m.pushedAtMs = now;
    if (!anyBroken)
        m.broken = false;
    else if (!m.broken || worst != m.worstRank)
    {
        m.broken = true;
        m.worstRank = worst;
        m.refDepth = worstDepth;
        m.improvedAtMs = now;
    }
    else if (worstDepth <= m.refDepth - PROGRESS_YARDS)
    {
        m.refDepth = worstDepth;
        m.improvedAtMs = now;
    }
    else if (worstDepth > m.refDepth)
        m.refDepth = worstDepth;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::NoClock)
        m.improvedAtMs = now;
#endif
    if (d.move == Move::Go && (m.lastDirection == NO_DIRECTION || TurnsFar<P>(m.lastDirection, d.candidate)))
        m.headedAtMs = now;
    NoteSwing(m, here, d.move == Move::Go && !p.flees ? d.candidate : NO_DIRECTION, out.rests && d.move == Move::Stand);
    m.lastDirection = d.move == Move::Go || (d.move == Move::Jump && STEERING_JUMP_WRONG(JumpKeepsHeading))
                          ? d.candidate
                          : NO_DIRECTION;
    if (leap.counts || p.flees)
        m.jumped = jumped;
    if (!p.flees)
        m.fled = {};
    else if constexpr (!IN_SPACE<P>)
        if (leap.counts)
        {
            Point const lands{leap.arc.x, leap.arc.y};
            float const homes = HomeYards(p, lands);
            if (!m.fled.known || HomesMoved(m.fled, p) || homes > HomeYards(p, m.fled.at))
                m.fled = {true, lands, homes};
        }
    m.leapt = p.flees && (m.leapt || (leap.counts && !p.gains[leap.candidate]));

    Report& report = out.report;
    report.flees = p.flees;
    report.stuckMs = m.broken ? now - m.improvedAtMs : 0;
    report.noProgress = m.broken && report.stuckMs >= NO_PROGRESS_MS;
    report.quietMs = now - m.pushedAtMs;
    if (in.bot.carried)
        report.state = State::Carried;
    else if (!p.canMove)
        report.state = State::CannotMove;
    else if (noGround)
        report.state = State::NoGround;
    else if (noWay)
        report.state = State::NoWay;
    else if (report.noProgress)
        report.state = State::NoProgress;
    else if (d.move == Move::Stand && out.refused > 0)
        report.state = State::Blocked;
    else
        report.state = held ? State::Held : State::Pressed;

#ifdef STEERING_RULES_MUTANTS
    mutantLastWorld.bot = in.bot;
    mutantLastWorld.unitCount = p.unitCount;
    std::copy_n(p.units, p.unitCount, mutantLastWorld.units.begin());
    mutantLastWorld.has = true;
#endif
    return out;
}

template <typename GroundTest, typename ArcTest>
Output Decide(Input const& in, GroundTest&& ground, ArcTest&& arc)
{
    return DecideIn<Point>(in, ground, arc);
}

// ... with no jump on offer
template <typename GroundTest>
Output Decide(Input const& in, GroundTest&& ground)
{
    Input walks = in;
    walks.jumps = Jumps::Never;
    return Decide(walks, ground, [](ArcAsk const&) { return ArcAnswer{}; });
}

// ... for a bot in open water (WaterDecides). `water(from, to)` returns a GroundAnswer for the straight line between
// two places: how far it is open water, NoFloor where the bot's own place is none. The land rule takes the memory of
// such a step through MemoryForLand, and no entry of Span::Height
template <typename WaterTest>
    requires std::is_invocable_r_v<GroundAnswer, WaterTest&, Point3 const&, Point3 const&>
OutputAt<Point3> Decide(Input const& in, WaterTest&& water)
{
    Input swims = in;
    swims.candidates = DIRECTIONS_IN_SPACE;
    swims.jumps = Jumps::Never;
    return DecideIn<Point3>(swims, water, [](ArcAsk const&) { return ArcAnswer{}; });
}

// The wobble row (AS.23; invariant 4's measure, which the selftest checks against its own): the move of a step as one
// value, a candidate, STANDING, or NO_DIRECTION for no order; NO_MOVE_YET before the first step and for a jump: what
// the bot did on one side says nothing about the other
constexpr std::uint8_t NO_MOVE_YET = 0xFE;
static_assert(TWO_PI / DIRECTIONS > 7.5f * TWO_PI / 360.0f, "two directions are more than 7.5 degrees apart");

inline std::uint8_t MoveOf(Decision const& decision)
{
    if (decision.move == Move::None)
        return NO_DIRECTION;
    if (decision.move == Move::Jump && !STEERING_JUMP_WRONG(JumpIsWalk))
        return NO_MOVE_YET;
    return decision.move == Move::Stand ? static_cast<std::uint8_t>(STANDING) : decision.candidate;
}

// Two moves apart: two directions more than 7.5 degrees apart, which is any two, in water too; standing and no order
// are values of their own
inline bool MovesApart(std::uint8_t a, std::uint8_t b) { return a != b; }

// The moves went A, B, then back to A, and the ground did not force the return: it refused B at this step, or A at the
// step before (the directions whose ground test did not pass)
inline bool Wobbles(std::uint8_t a, std::uint8_t b, std::uint8_t c, DirectionSet const& refusedBefore,
                    DirectionSet const& refusedNow)
{
    if (a == NO_MOVE_YET || b == NO_MOVE_YET || !MovesApart(a, b) || MovesApart(a, c))
        return false;
    bool const forced = (b < CANDIDATES_MAX && refusedNow.Has(DirectionOf(b))) ||
                        (c < CANDIDATES_MAX && refusedBefore.Has(DirectionOf(c)));
    return !forced;
}

// Whether two directions are at most 15 degrees apart: in water none but two level ones are so near
inline bool Beside(std::size_t a, std::size_t b)
{
    return a == b || (a < DIRECTIONS && b < DIRECTIONS && StepsApart(a, b) <= 1);
}

// Quick back and forth (AV.13): the bot turned by more than a commitment lets go free (30 degrees, 50 in water) and is
// back within 15 of the old heading inside a second, whatever forced it. Standing between is no turn. A step brings one
// at most
struct QuickTurns
{
    static constexpr std::size_t KEPT = 12;
    static constexpr std::uint32_t WITHIN_MS = 1000;

    std::array<std::uint8_t, KEPT> moves{};  // a ring: moves[(taken - 1) % KEPT] is the last step's
    std::array<std::uint32_t, KEPT> atMs{};
    std::uint32_t taken = 0;
    std::uint32_t count = 0;

    // P as in the rule that decided the step
    template <typename P = Point>
    void Add(std::uint8_t move, std::uint32_t nowMs)
    {
        bool away = false;
        bool back = false;
        bool const turned = move < CANDIDATES_MAX && taken && moves[(taken - 1) % KEPT] != move;
        for (std::size_t j = 1; turned && !back && j <= std::min<std::size_t>(taken, KEPT); ++j)
        {
            std::size_t const i = (taken - j) % KEPT;
            if (nowMs - atMs[i] > WITHIN_MS || moves[i] == NO_MOVE_YET)
                break;
            if (moves[i] >= CANDIDATES_MAX)
                continue;
            back = away && Beside(DirectionOf(moves[i]), DirectionOf(move));
            // On land the ring may hold a slant from before the bot came up
            bool const slant = moves[i] >= DIRECTIONS;
            away = away || (slant ? TurnsFar<Point3>(moves[i], move) : TurnsFar<P>(moves[i], move));
        }
        count += back ? 1 : 0;
        moves[taken % KEPT] = move;
        atMs[taken % KEPT] = nowMs;
        ++taken;
    }
};

constexpr std::size_t WOBBLE_TEXT_MAX = 480;  // the row's text with its end, cut to fit

struct WobbleCut
{
    std::size_t length = 0;
    std::size_t written = 0;  // entries in the text
    std::size_t cut = 0;      // entries cut, lowest rank first
};

// A direction's name in the wobble row's text: the degrees of its bearing, with `u` or `d` for a slant up or down; `up`
// and `down` straight; `s` standing, `-` no order
inline void MoveName(char* text, std::size_t size, std::uint8_t move)
{
    if (move < DIRECTIONS)
        std::snprintf(text, size, "%u", static_cast<unsigned>(move) * 360u / static_cast<unsigned>(DIRECTIONS));
    else if (move < STRAIGHT_UP)
        std::snprintf(text, size, "%u%c", move % 8u * 45u, move < SLANTS_DOWN ? 'u' : 'd');
    else if (move < DIRECTIONS_IN_SPACE)
        std::snprintf(text, size, "%s", move == STRAIGHT_UP ? "up" : "down");
    else
        std::snprintf(text, size, "%s", move == STANDING ? "s" : "-");
}

// ... and a way in it: `<x>/<y>`, in water with its height `<x>/<y>/<z>`, of a level `-/-/<z>`
template <typename P>
int WayText(char* out, std::size_t size, P const& way, [[maybe_unused]] Span span)
{
    if constexpr (IN_SPACE<P>)
    {
        if (span == Span::Height)
            return std::snprintf(out, size, "-/-/%.1f", way.z);
        if (span == Span::Space)
            return std::snprintf(out, size, "%.1f/%.1f/%.1f", way.x, way.y, way.z);
    }
    return std::snprintf(out, size, "%.1f/%.1f", way.x, way.y);
}

// The wobble row's text, enough to draw the step again (AS26): `wobble <A> <B> <C> f<facing>` (degrees; MoveName), in
// water ` room<yards>` up to the ceiling, ` w<direction>:<yards>` for each direction refused with the yards the ground
// reached, then `; h <x>/<y>` for each chaser's home a fleeing bot runs from (AwayFrom, its place from the bot's;
// AS27b), then `; <rank><o|i> <way> r<range>` for each measured entry, highest rank first: `o` farther than, `i`
// within, its anchor's place from the bot's (WayText), a moving unit's ` v<way>` (yards a second) and ` c` when it
// chases the bot. What does not fit is cut by rank, lowest first, and ends the text as ` +<count>`. No comma: it is the
// row's separator
template <typename P>
WobbleCut WobbleText(char* out, std::size_t cap, std::uint8_t a, std::uint8_t b, std::uint8_t c, PreparedAt<P> const& p,
                     DirectionSet const& refused, float const* reached)
{
    constexpr std::size_t END_ROOM = 8;  // " +<count>"
    WobbleCut made;
    if (!out || cap < 2 * END_ROOM)
        return made;
    out[0] = '\0';
    auto add = [&](char const* part)
    {
        std::size_t const size = std::strlen(part);
        if (made.length + size + END_ROOM >= cap)
            return false;
        std::memcpy(out + made.length, part, size + 1);
        made.length += size;
        return true;
    };
    std::array<std::array<char, 8>, 3> moves{};
    MoveName(moves[0].data(), moves[0].size(), a);
    MoveName(moves[1].data(), moves[1].size(), b);
    MoveName(moves[2].data(), moves[2].size(), c);
    std::array<char, 96> part{};
    float const facing = std::remainder(p.bot.facing, TWO_PI) * 360.0f / TWO_PI;
    std::snprintf(part.data(), part.size(), "wobble %s %s %s f%.0f", moves[0].data(), moves[1].data(), moves[2].data(),
                  facing < 0.0f ? facing + 360.0f : facing);
    add(part.data());
    if constexpr (IN_SPACE<P>)
    {
        std::snprintf(part.data(), part.size(), " room%.1f", p.ceiling - p.bot.z);
        add(part.data());
    }
    for (std::size_t k = 0; k < (IN_SPACE<P> ? DIRECTIONS_IN_SPACE : DIRECTIONS); ++k)
        if (refused.Has(k))
        {
            MoveName(moves[0].data(), moves[0].size(), static_cast<std::uint8_t>(k));
            std::snprintf(part.data(), part.size(), " w%s:%.1f", moves[0].data(), reached ? reached[k] : 0.0f);
            add(part.data());
        }
    std::size_t const measured = p.rankStart[RANKS_MAX];
    std::size_t left = measured;
    for (std::size_t e = 0; e < p.listCount; ++e)
        left += p.entries[e].kind == Kind::AwayFrom ? 1 : 0;
    for (std::size_t e = 0; e < p.listCount && !made.cut; ++e)
    {
        Entry const& entry = p.entries[e];
        if (entry.kind != Kind::AwayFrom)
            continue;
        std::snprintf(part.data(), part.size(), "; h %.1f/%.1f", entry.x - p.bot.x, entry.y - p.bot.y);
        if (!add(part.data()))
            made.cut = left;
        else
        {
            ++made.written;
            --left;
        }
    }
    P const bot = PlaceAt<P>(p.bot.x, p.bot.y, p.bot.z);
    for (std::size_t i = 0; i < measured && !made.cut; ++i)
    {
        std::size_t const e = p.byRank[i];
        Entry const& entry = p.entries[e];
        P place = PlaceAt<P>(entry.x, entry.y, entry.z);
        P velocity{};
        bool chases = false;
        if (entry.anchor != Anchor::Point)
        {
            Unit const& unit = UnitOfEntry(p, e);
            place = PlaceAt<P>(unit.x, unit.y, unit.z);
            if (entry.anchor == Anchor::Offset)
                place = Add(place, p.offsets[e]);
            velocity = VelocityIn<P>(unit);
            chases = AnchorChases(entry, unit, bot);
        }
        std::size_t size = 0;
        auto const grown = [&](int more) { size = std::min(part.size() - 1, size + std::max(more, 0)); };
        grown(std::snprintf(part.data(), part.size(), "; %u%c ", static_cast<unsigned>(entry.rank),
                            entry.kind == Kind::FartherThan ? 'o' : 'i'));
        grown(WayText(part.data() + size, part.size() - size, Sub(place, bot),
                      entry.anchor == Anchor::Point ? entry.span : Span::Space));
        grown(std::snprintf(part.data() + size, part.size() - size, " r%.1f", entry.range));
        if (Dot(velocity, velocity) > 0.0f)
        {
            grown(std::snprintf(part.data() + size, part.size() - size, " v"));
            grown(WayText(part.data() + size, part.size() - size, velocity, Span::Space));
        }
        if (chases)
            grown(std::snprintf(part.data() + size, part.size() - size, " c"));
        if (!add(part.data()))
        {
            made.cut = left;
            break;
        }
        ++made.written;
        --left;
    }
    if (made.cut)
    {
        int const size = std::snprintf(out + made.length, cap - made.length, " +%zu", made.cut);
        if (size > 0)
            made.length += static_cast<std::size_t>(size);
    }
    return made;
}

// The watch (AS16, AS.31; INTERFACE.md §19.6): the layer's third state, beside inactive and active. A raw order that
// moves a bot outside a fight arms it, and it stays armed while the bot moves so; while armed and no source has
// entries, the layer reads its near picture every WATCH_MS and says which creatures have the bot's attention. It issues
// no order and refuses none
constexpr float ATTENTION_YARDS = 30.0f;              // the quest executor's engage distance
constexpr float ATTENTION_SECONDS = HORIZON_SECONDS;  // how far ahead a longer reach counts as entered
constexpr std::uint32_t WATCH_MS = 500;
// AZ20b: how often a bot that only stands is looked at: a creature at a run is seen twice before it is within reach
constexpr std::uint32_t STAND_WATCH_MS = 1000;

// What arms the watch at a raw order and keeps it armed at its step. AS15 (AS.56): a recovering bot is watched standing
// or not; through the combat flag while its recovery runs (a reset's end can come before the core's last reference
// ends; a fight that begins ends the recovery), while the flag is down when only its sickness keeps it recovering.
// AV4d: a stop does not end a walk whose order stands: the core starts it again by itself and asks no one (a mount's
// cast, a stun). AV4e: nor does a fight, after which the order goes on. AZ20b: a bot that only stands is watched too,
// so it does not stay where a creature far too strong for it comes within reach (StrongNear)
struct WatchIn
{
    bool moves = false;     // the order moves the bot (a turn only while a spline runs); at a step: a spline runs
    bool ordered = false;   // at a step: the walk's order stands, also while no spline runs
    bool inFight = false;   // the bot is in combat
    bool ghost = false;     // dead or a ghost
    bool aboard = false;    // on a transport or a vehicle
    bool inFlight = false;  // on a flight path
    bool resting = false;   // its recovery runs (AwarenessRules::Recovery: begun, not ended)
    bool sick = false;      // recovering only by its sickness (AS.57)
    bool guarded = false;   // AZ20b: the watch may lead it off when it stands: nobody else has a say in where it is
    bool posted = false;    // LI27e: it stands in a dungeon, where the run has the say: the watch only wakes it
};

inline bool Watches(WatchIn const& in)
{
    if (in.ghost || in.aboard || in.inFlight)
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WatchEndsAtStop)
        return in.resting || (!in.inFight && (in.moves || in.sick));
    if (mutant == Mutant::WatchEndsInFight)
        return in.resting || (!in.inFight && (in.moves || in.ordered || in.sick));
    if (mutant == Mutant::StandUnwatched)
        return in.resting || in.ordered || (!in.inFight && (in.moves || in.sick));
#endif
    return in.resting || in.ordered || (!in.inFight && (in.moves || in.sick || in.guarded || in.posted));
}

// AZ20b: the bot only stands: no walk, no fight, no recovery, and the watch may lead it off
inline bool Stands(WatchIn const& in)
{
    bool ordered = in.ordered;
#ifdef STEERING_RULES_MUTANTS
    ordered = ordered && mutant != Mutant::StandLooksOnOrder;
#endif
    bool led = in.guarded;
#ifdef STEERING_RULES_MUTANTS
    led = led || (in.posted && mutant == Mutant::PostedLeads);
#endif
    return Watches(in) && led && !in.moves && !ordered && !in.inFight && !in.resting && !in.sick;
}

// LI27e: the bot only stands in a dungeon: looked at as one that only stands, and woken, never led off
inline bool Posted(WatchIn const& in)
{
    return Watches(in) && in.posted && !in.guarded && !in.moves && !in.ordered && !in.inFight && !in.resting &&
           !in.sick;
}

// Whether the armed watch looks at its step: not while the bot only stands with its walk's order. A look there would
// end the walk at the bot's own place. Nor in a fight, which only a recovery's watch looks through
inline bool Looks(WatchIn const& in)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WatchLooksAtStop)
        return Watches(in) && (in.resting || !in.inFight);
    if (mutant == Mutant::WatchLooksInFight)
        return Watches(in) && (in.moves || in.resting || in.sick);
#endif
    return Watches(in) && (in.resting || (!in.inFight && (in.moves || in.sick || Stands(in))));
}

// The refusal (§7) by the layer's state: only a source's entries refuse a raw order, the watch never does. Nor do the
// fight's own sources alone (CF13c, PHASES-D-E.md FP3; Steering::OnlyFightSources: Fight, Shift, Stand): another
// movement takes the bot then and neither gives an order until that movement ended; with any other source the refusal
// is as before
inline bool RefusesRaw(bool listActive, [[maybe_unused]] bool watching, bool fightOnly = false)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WatchRefuses)
        return listActive || watching;
    if (mutant == Mutant::FightRefuses)
        return listActive;
#endif
    return listActive && !fightOnly;
}

// The watching bot: its place, its move now (its spline's direction at the spline's speed; none while it stands) and
// the distance its pet follows at (AS.24)
struct Watcher
{
    float x = 0.0f;
    float y = 0.0f;
    Point velocity;
    float petYards = 0.0f;
};

// The creatures with the bot's attention: their indices in the picture and their ids, in the picture's order
struct AttentionList
{
    std::size_t count = 0;
    std::array<std::uint8_t, UNITS_MAX> unit{};
    std::array<std::uint64_t, UNITS_MAX> id{};
};

// A creature that would attack: an enemy with an aggro reach against this bot (a player or a neutral creature has
// none) that fights it, or that the engine could let start on it (InBandAndSight, AT.5)
inline bool WouldAttack(Unit const& unit)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::AttentionAnySide)
        return true;
    if (mutant == Mutant::ThreatBandsFighter)
        return unit.side == Side::Enemy && unit.aggroReach > 0.0f && InBandAndSight(unit);
#endif
    return unit.side == Side::Enemy && unit.aggroReach > 0.0f && (Fights(unit) || InBandAndSight(unit));
}

// AT60 (§3.13 rule 1): a creature that fights someone else or runs home starts no fight. It has no default keep-out
// and is near no resting bot; attention, sight and height measure every creature at its own place (AS.31's disc). WP66:
// a player that fights a creature can turn on the bot whenever it likes, so it is never busy
inline bool Busy(Unit const& unit)
{
    return !unit.player && (unit.state == UnitState::RunsHome || unit.state == UnitState::FightsOther);
}

inline Point KeepOutAnchor(Unit const& unit) { return Point{unit.x, unit.y}; }

// Whether that disc (the reach plus the margin and the pet's distance) covers the bot now or within
// ATTENTION_SECONDS, both moving straight on
inline bool KeepOutComes(Watcher const& bot, Unit const& unit)
{
    Point const from = Sub(KeepOutAnchor(unit), Point{bot.x, bot.y});
#ifdef STEERING_RULES_MUTANTS
    bool const still = mutant == Mutant::AttentionStill;
#else
    bool constexpr still = false;
#endif
    Point const closing = Sub(still ? Point{} : Velocity(unit), bot.velocity);
    float const reach = unit.aggroReach + AGGRO_MARGIN_YARDS + std::max(0.0f, bot.petYards);
    return SegmentMin(from, Add(from, Scale(closing, ATTENTION_SECONDS))) < reach;
}

// Attention (AS.31): a creature that would attack has it within ATTENTION_YARDS, or when the bot's movement enters its
// default keep-out's disc within ATTENTION_SECONDS (KeepOutComes). A reach shorter than 30 yd counts too: a rider
// enters it from beyond 30 yd within the second. WP67a: a player the bot keeps away from has it wherever the near
// picture holds it (whether it is in the way, the walk's circles say: WayCircleRules.h)
inline bool HasAttention(Watcher const& bot, Unit const& unit)
{
    if (!WouldAttack(unit))
        return false;
    if (IsThreat(unit))
        return true;
    Point const from = Sub(KeepOutAnchor(unit), Point{bot.x, bot.y});
    if (Dot(from, from) <= ATTENTION_YARDS * ATTENTION_YARDS)
        return true;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::AttentionNearOnly)
        return false;
#endif
    return KeepOutComes(bot, unit);
}

// AS15 (AS.56): recovery's near. A creature that would attack whose default keep-out covers the bot's place now or
// within ATTENTION_SECONDS, the creature moving straight on and the bot standing: attention's keep-out clause without
// its 30 yd circle (the walk's attack range; a resting bot measures "near" by the creature's reach). A busy one is
// never near (AT60): it starts no fight
inline bool RecoveryNear(Watcher const& bot, Unit const& unit)
{
    if (!WouldAttack(unit) || Busy(unit))
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::RecoverCircle)
    {
        Point const from = Sub(KeepOutAnchor(unit), Point{bot.x, bot.y});
        if (Dot(from, from) <= ATTENTION_YARDS * ATTENTION_YARDS)
            return true;
    }
#endif
    Watcher standing = bot;
    standing.velocity = Point{};
    return KeepOutComes(standing, unit);
}

inline bool AnyRecoveryNear(Watcher const& bot, Unit const* units, std::size_t unitCount)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
        if (RecoveryNear(bot, units[u]))
            return true;
    return false;
}

// AT1b (AT.5): whether the bot's sight of a unit enters its rules: an enemy that would attack, does not fight the bot
// and keeps out at its own place within its band. A busy one keeps no one out (AT60): its sight decides nothing
inline bool SightMatters(Unit const& unit)
{
    return unit.side == Side::Enemy && unit.aggroReach > 0.0f && !Fights(unit) && !Busy(unit) &&
           unit.heightToBot <= unit.bandYards;
}

// AT1b: whether that sight decides the step: the unit has attention or is near when in sight (HasAttention,
// RecoveryNear), so the near fill asks the engine for it. Otherwise the sight changes neither, and the unit keeps
// what the bot last knew of it
inline bool SightDecides(Watcher const& bot, Unit unit)
{
    if (!SightMatters(unit))
        return false;
    unit.inSight = true;
    unit.unseenSeconds = 0.0f;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::SightAskedNearOnly)
    {
        Point const from = Sub(KeepOutAnchor(unit), Point{bot.x, bot.y});
        return Dot(from, from) <= ATTENTION_YARDS * ATTENTION_YARDS;
    }
#endif
    return HasAttention(bot, unit) || RecoveryNear(bot, unit);
}

// AT1b: the near fill's memory of one unit's sight, kept by its id across reads (the near picture is rebuilt at each):
// the last answer (the awareness picture's or the engine's) and when it was taken, and when the bot last saw the unit
struct SightMemo
{
    std::uint64_t id = 0;
    bool known = false;
    bool sight = true;
    bool seenEver = false;
    std::uint32_t checkedMs = 0;
    std::uint32_t seenMs = 0;
    // AT2a3: the engine's sight of the point of the bot's way nearest to the unit, asked while the bot's place is out
    // of the unit's sight (WaySightPoint)
    bool wayKnown = false;
    bool waySight = false;
    std::uint32_t wayCheckedMs = 0;
};

// An answer taken at `atMs` (a millisecond clock that may wrap), unless the memory holds a later one
inline void TakeSight(SightMemo& memo, bool sight, std::uint32_t atMs)
{
    if (memo.known && static_cast<std::int32_t>(atMs - memo.checkedMs) < 0)
        return;
    memo.known = true;
    memo.sight = sight;
    memo.checkedMs = atMs;
    if (sight && (!memo.seenEver || static_cast<std::int32_t>(atMs - memo.seenMs) > 0))
    {
        memo.seenEver = true;
        memo.seenMs = atMs;
    }
}

// Whether the engine is asked again for a unit whose sight decides: no answer yet, or one SIGHT_RECHECK_MS old
inline bool SightStale(SightMemo const& memo, std::uint32_t nowMs)
{
    return !memo.known || nowMs - memo.checkedMs >= SIGHT_RECHECK_MS;
}

// AT2a3 (AT.5): the engine asks its sight when the creature's range passes, from where the bot is then, as it does
// its band (HeightToWay). So a unit out of the bot's sight where the bot stands is asked again from the point of the
// bot's way nearest to the unit's anchor, where the way runs within `radius` of it: a creature behind a tree or a
// rise that the way leads up to is in sight before the bot is inside its reach. False when the nearest point is the
// bot's place (way[0]) or no piece of the way comes within the radius
inline bool WaySightPoint(Point anchor, float radius, Point const* way, float const* wayZ, std::size_t count, Point& at,
                          float& atZ)
{
    float best = radius * radius;
    bool found = false;
    for (std::size_t i = 1; i < count; ++i)
    {
        Point const along = Sub(way[i], way[i - 1]);
        float const length = Dot(along, along);
        float const t = length > 0.0f ? std::clamp(Dot(Sub(anchor, way[i - 1]), along) / length, 0.0f, 1.0f) : 0.0f;
        Point const point{way[i - 1].x + t * along.x, way[i - 1].y + t * along.y};
        Point const off = Sub(point, anchor);
        float const distance = Dot(off, off);
        if (distance > best)
            continue;
        best = distance;
        at = point;
        atZ = wayZ[i - 1] + t * (wayZ[i] - wayZ[i - 1]);
        found = true;
    }
    if (!found)
        return false;
    Point const fromPlace = Sub(at, way[0]);
    return Dot(fromPlace, fromPlace) > WAY_SIGHT_MOVE_YARDS * WAY_SIGHT_MOVE_YARDS;
}

// Whether the way's sight is asked again: no answer yet, or one SIGHT_RECHECK_MS old
inline bool WaySightStale(SightMemo const& memo, std::uint32_t nowMs)
{
    return !memo.wayKnown || nowMs - memo.wayCheckedMs >= SIGHT_RECHECK_MS;
}

// The way's answer at `atMs`; a unit in sight of the bot's way counts as seen then, so it lapses as one lost from sight
// when the way turns away from it
inline void TakeWaySight(SightMemo& memo, bool sight, std::uint32_t atMs)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::SightAtPlaceAlone)
        return;
#endif
    memo.wayKnown = true;
    memo.waySight = sight;
    memo.wayCheckedMs = atMs;
    if (sight && (!memo.seenEver || static_cast<std::int32_t>(atMs - memo.seenMs) > 0))
    {
        memo.seenEver = true;
        memo.seenMs = atMs;
    }
}

// The unit's sight from its memory: an unknown sight is in sight (the unit counts, as before AT1b), as is one in sight
// of the bot's way (AT2a3); one out of sight has been for as long as since the bot last saw it, and one never seen has
// been past the lapse
inline void SightInto(SightMemo const& memo, std::uint32_t nowMs, Unit& unit)
{
    unit.inSight = !memo.known || memo.sight || (memo.wayKnown && memo.waySight);
    if (unit.inSight)
    {
        unit.unseenSeconds = 0.0f;
        return;
    }
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::SightNeverSeenGraced && !memo.seenEver)
    {
        unit.unseenSeconds = static_cast<float>(nowMs - memo.checkedMs) / 1000.0f;
        return;
    }
#endif
    unit.unseenSeconds = memo.seenEver ? static_cast<float>(nowMs - memo.seenMs) / 1000.0f : LapseSeconds(unit);
}

inline AttentionList Attend(Watcher const& bot, Unit const* units, std::size_t unitCount)
{
    AttentionList list;
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
        if (HasAttention(bot, units[u]))
        {
            list.unit[list.count] = static_cast<std::uint8_t>(u);
            list.id[list.count++] = units[u].id;
        }
    return list;
}

// Whether a creature has attention now that had none at the list before (the watch's wake)
inline bool AnyNew(AttentionList const& before, AttentionList const& now)
{
    for (std::size_t i = 0; i < now.count; ++i)
    {
        bool known = false;
        for (std::size_t j = 0; j < before.count && !known; ++j)
            known = before.id[j] == now.id[i];
        if (!known)
            return true;
    }
    return false;
}

// LI27e: what wakes a bot that is posted in a dungeon: a creature with attention now that had none (it came within
// ATTENTION_YARDS), or the first one whose reach comes over the bot (RecoveryNear), which may have stood in sight all
// along. `unit`: the nearest of those that wake it, an index into the picture
struct PostNotice
{
    bool wakes = false;
    bool reached = false;  // a creature's reach is over the bot now: the next question's `nearBefore`
    std::size_t unit = 0;
};

inline PostNotice NoticeAtPost(Watcher const& bot, Unit const* units, std::size_t unitCount,
                               AttentionList const& before, bool nearBefore)
{
    PostNotice notice;
    notice.reached = AnyRecoveryNear(bot, units, unitCount);
    bool comesNear = notice.reached && !nearBefore;
#ifdef STEERING_RULES_MUTANTS
    comesNear = comesNear && mutant != Mutant::PostedNewOnly;
#endif
    float best = 0.0f;
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        if (!HasAttention(bot, units[u]))
            continue;
        bool const known = std::find(before.id.begin(), before.id.begin() + before.count, units[u].id) !=
                           before.id.begin() + before.count;
        if (known && !(comesNear && RecoveryNear(bot, units[u])))
            continue;
        Point const from = Sub(KeepOutAnchor(units[u]), Point{bot.x, bot.y});
        float const distance = Dot(from, from);
        if (notice.wakes && distance >= best)
            continue;
        notice.wakes = true;
        notice.unit = u;
        best = distance;
    }
    return notice;
}

// What the walk's rule (WalkChoiceRules.h) and its caller ask of a way and of a creature with the bot's attention
constexpr float WAY_AHEAD_YARDS = 25.0f;  // the walk heads for this place on its way
constexpr float WAY_POINT_YARDS = 3.0f;   // the walk's entry: within this of its point
constexpr std::size_t WAY_POINTS = 64;

struct Way
{
    std::array<Point, WAY_POINTS> points{};  // the bot's place, then the spline's points on
    std::size_t count = 0;
};

// AT2a3: a way with its heights, the bot's place first: where the bot will stand when a creature's range passes, the
// band's measure (HeightToWay)
struct WayHeights
{
    std::array<Point, WAY_POINTS> points{};
    std::array<float, WAY_POINTS> z{};
    std::size_t count = 0;
};

// AT61b: an order point this near a walk's noted order is that walk's order (Steering::NoteWalkEnd)
constexpr float NOTED_ORDER_YARDS = 0.5f;

// AT61b: a walk that orders a carried piece of its way notes the order's point and its own end (the travel walk: the
// carried end of its order to a waypoint, a link's stored point or a probed point, its own end the waypoint or the
// stand point round the goal; GoTo's approach: the point within its lookahead, its own end the judged way's end).
// Every other mover orders its own end. AV4e: `place` is where the caller walks to: the trip's own end, GoTo's place
struct WalkEnd
{
    Point order;
    Point end;
    bool noted = false;
    float endZ = 0.0f;
    Point place{};
    float placeZ = 0.0f;
};

// AT61b: the end the bot's point order walks to: the noted walk's own end where the order is that walk's, else the
// order's own point (a plain order; the core cuts any order's long way into the pieces one move packet carries,
// PointMovementGenerator)
inline Point OrderEndOf(Point orderPoint, WalkEnd const& noted)
{
    bool walks = noted.noted && Length(Sub(orderPoint, noted.order)) <= NOTED_ORDER_YARDS;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkOrderEndOnly)
        walks = false;
#endif
    return walks ? noted.end : orderPoint;
}

// The point this far along the way, never past its end
inline Point Ahead(Way const& way, float yards)
{
    if (!way.count)
        return {};
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const d = Sub(way.points[i], way.points[i - 1]);
        float const piece = Length(d);
        if (piece > 0.0f && piece >= yards)
            return Add(way.points[i - 1], Scale(d, yards / piece));
        yards -= piece;
    }
    return way.points[way.count - 1];
}

inline float CrossOf(Point a, Point b) { return a.x * b.y - a.y * b.x; }

// The nearest two pieces come: none where they cross, else an end's distance from the other piece
inline float PieceToPiece(Point a, Point b, Point c, Point d)
{
    Point const ab = Sub(b, a);
    Point const cd = Sub(d, c);
    float const den = CrossOf(ab, cd);
    if (den != 0.0f)
    {
        Point const ac = Sub(c, a);
        float const t = CrossOf(ac, cd) / den;
        float const u = CrossOf(ac, ab) / den;
        if (t >= 0.0f && t <= 1.0f && u >= 0.0f && u <= 1.0f)
            return 0.0f;
    }
    return std::min(std::min(SegmentMin(Sub(c, a), Sub(d, a)), SegmentMin(Sub(c, b), Sub(d, b))),
                    std::min(SegmentMin(Sub(a, c), Sub(b, c)), SegmentMin(Sub(a, d), Sub(b, d))));
}

// The nearest a point that moves straight from a to b comes to the way
inline float FromWay(Way const& way, Point a, Point b)
{
    if (way.count == 1)
        return SegmentMin(Sub(a, way.points[0]), Sub(b, way.points[0]));
    float nearest = std::numeric_limits<float>::max();
    for (std::size_t i = 1; i < way.count; ++i)
        nearest = std::min(nearest, PieceToPiece(a, b, way.points[i - 1], way.points[i]));
    return nearest;
}

// A creature's default keep-out as the layer makes it (§4, AddDefaults): its centre now and its radius; false when it
// has none (it targets or fights the bot, or would not attack). A free one's centre moves with it
inline bool KeepOutOf(Unit const& unit, float petYards, Point& centre, float& radius)
{
    Entry made;
    if (!AddDefaults(&unit, 1, nullptr, 0, 0, petYards, false, &made, 1))
        return false;
    centre = made.anchor == Anchor::Unit ? Point{unit.x, unit.y} : Point{made.x, made.y};
    radius = made.range;
    return true;
}

// "On the way" (AS18a): its keep-out touches the way, or it moves onto it within ATTENTION_SECONDS, straight on
inline bool OnWay(Unit const& unit, float petYards, Way const& way)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkOffWay)
        return way.count > 0;
#endif
    Point centre;
    float radius = 0.0f;
    if (!way.count || !KeepOutOf(unit, petYards, centre, radius))
        return false;
    Point const to = unit.state == UnitState::Free ? Add(centre, Scale(Velocity(unit), ATTENTION_SECONDS)) : centre;
    return FromWay(way, centre, to) < radius;
}

// What the awareness picture says of a creature with attention (AS.51)
enum class Judged : std::uint8_t
{
    Take,
    Leave,
    Unknown  // the picture lacks it or cannot judge it: not takeable
};

// A creature with the bot's attention, as the walk's attack reads it
struct Met
{
    Unit unit;            // its near picture's unit, the same as in the picture handed in
    bool wanted = false;  // its order's target
    Judged judged = Judged::Unknown;
};

inline bool Takeable(Met const& met)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkUnknownTakes)
        return met.judged != Judged::Leave;
#endif
    // WP66: never a player the bot keeps away from
    return !met.unit.player && met.judged == Judged::Take;
}

inline bool Wanted(std::uint64_t id, Met const* met, std::size_t metCount)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkRoundsTarget)
        return false;
#endif
    for (std::size_t i = 0; i < metCount; ++i)
        if (met[i].wanted && met[i].unit.id == id)
            return true;
    return false;
}

// The walk's entries as its source sets them (AS.32): within WAY_POINT_YARDS of the point ahead, and the order's
// targets' default keep-outs dropped. The first entry is the walk's
inline std::size_t WalkEntries(Point point, Met const* met, std::size_t metCount, std::uint8_t walkRank, Entry* out,
                               std::size_t outMax)
{
    if (!outMax)
        return 0;
    std::size_t count = 0;
    Entry& walk = out[count++];
    walk = Entry{};
    walk.anchor = Anchor::Point;
    walk.x = point.x;
    walk.y = point.y;
    walk.kind = Kind::Within;
    walk.range = WAY_POINT_YARDS;
    walk.rank = walkRank;
    for (std::size_t i = 0; i < metCount && count < outMax; ++i)
    {
        if (!Wanted(met[i].unit.id, met, metCount))
            continue;
        Entry& drop = out[count++];
        drop = Entry{};
        drop.anchor = Anchor::Unit;
        drop.unitId = met[i].unit.id;
        drop.kind = Kind::DefaultDrop;
        drop.rank = walkRank;
    }
    return count;
}

// How near a way round passes the circle of a creature the bot knows (WayRoundRules::Answer::leastEdge; AV.24)
struct WayEdge
{
    std::uint64_t id = 0;
    float yards = 0.0f;
    bool passed = false;  // the next piece passes it at another height (WayRoundRules::PassedAtHeight; AV.35)
};

// The entries of a walk with a way round under it: the way's next point, handed over once the last is passed, and the
// margin of every creature the way passes nearer than the layer keeps by itself, else the bot stands before a gap its
// way goes through. One passed at another height has no keep-out. The first entry is the walk's
inline std::size_t WayEntries(Point next, WayEdge const* edges, std::size_t edgeCount, std::uint8_t walkRank,
                              Entry* out, std::size_t outMax)
{
    if (!outMax)
        return 0;
    std::size_t count = 0;
    Entry& walk = out[count++];
    walk = Entry{};
    walk.anchor = Anchor::Point;
    walk.x = next.x;
    walk.y = next.y;
    walk.kind = Kind::Within;
    walk.range = WAY_AIM_YARDS;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WayAimPassed)
        walk.range = WAY_PASSED_YARDS;
#endif
    walk.rank = walkRank;
    walk.way = true;
    for (std::size_t i = 0; i < edgeCount && count < outMax; ++i)
    {
        float stray = WAY_STRAY_YARDS;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::WayMarginExact)
            stray = 0.0f;
#endif
        if (!edges[i].passed && edges[i].yards - stray >= AGGRO_MARGIN_YARDS)
            continue;
        Entry& margin = out[count++];
        margin = Entry{};
        margin.anchor = Anchor::Unit;
        margin.unitId = edges[i].id;
        margin.kind = edges[i].passed ? Kind::DefaultDrop : Kind::DefaultMargin;
        margin.range = edges[i].passed ? 0.0f : edges[i].yards - stray;
        margin.rank = walkRank;
    }
    return count;
}

// The bot as the attention of a held walk reads it (AS18b): walking the rest of its way at its speed (towards the
// place WAY_AHEAD_YARDS on), not the layer's move round, which turns its heading off the creature and drops the
// attention a reach beyond ATTENTION_YARDS gave (lab10: a handback about 200 ms after each go round)
inline Watcher AlongWay(Watcher bot, Way const& rest, float speed)
{
    bot.velocity = {};
    Point const d = Sub(Ahead(rest, WAY_AHEAD_YARDS), Point{bot.x, bot.y});
    float const length = Length(d);
    if (length > 0.1f)
        bot.velocity = Scale(d, speed / length);
    return bot;
}

// AT2a: the walk's refused attacks already written (`walk refused <word>`): a row once per creature and word and
// REFUSED_ROW_MS. The walk asks again at every look, and a few creatures and words can be refused in turn
constexpr std::uint32_t REFUSED_ROW_MS = 60000;
constexpr std::size_t REFUSED_ROWS = 8;

struct RefusedRow
{
    std::uint64_t id = 0;
    std::string_view word;  // a literal
    std::uint32_t atMs = 0;
};

struct RefusedRows
{
    std::array<RefusedRow, REFUSED_ROWS> rows{};
    std::size_t next = 0;  // the oldest, overwritten by the next new pair
};

// Whether the row of this creature and word is due, and notes it written at nowMs (a millisecond clock that may wrap)
inline bool TakeRefusedRow(RefusedRows& memo, std::uint64_t id, std::string_view word, std::uint32_t nowMs)
{
    for (RefusedRow& row : memo.rows)
        if (row.id == id && row.word == word)
        {
            if (nowMs - row.atMs < REFUSED_ROW_MS)
                return false;
            row.atMs = nowMs;
            return true;
        }
    memo.rows[memo.next] = {id, word, nowMs};
    memo.next = (memo.next + 1) % REFUSED_ROWS;
    return true;
}

// AT62 (§3.13 rule 4): the attack begins. One path from the walk to the fight, whoever picked the
// creature: the order's held target of a kill is the quest executor's own engagement, run at once; every other
// creature goes through the attack door; the held target of other work (talk, use, an object, an event's giver) is
// never attacked. The fight opens within OPEN_YARDS and in sight. A creature out of either stays chosen: the caller
// counts it wanted (its keep-out dropped) and the bot keeps to its way, which leads there
constexpr float OPEN_YARDS = 30.0f;         // the quest executor's QUEST_ENGAGE_YARDS
constexpr std::uint32_t CHOSEN_MS = 15000;  // the longest a creature stays chosen before it is answered afresh

// AU1: the creature a walk's caller names as the one it walks to fight (Steering::NoteWalkGoal). The stamp holds
// while it is renewed, WALK_GOAL_MS after the last note; it ends at a fight's begin and at the creature's death
constexpr std::uint32_t WALK_GOAL_MS = 2000;

struct WalkGoal
{
    std::uint64_t id = 0;
    std::uint32_t atMs = 0;
};

inline bool WalkGoalHolds(WalkGoal const& noted, std::uint32_t now, bool fighting, bool alive)
{
    if (!noted.id || fighting || !alive)
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkGoalNoLapse)
        return true;
#endif
    return now - noted.atMs < WALK_GOAL_MS;
}

// PI1: the creatures a walk's caller names beside its goal (Steering::NoteWalkBeside), the oldest first. No stamp: a
// walk's caller ticks more rarely than the goal's stamp holds, so each stays named until it is gone; past the bound
// the oldest goes
constexpr std::size_t WALK_BESIDE_MAX = 8;
using WalkBeside = std::array<std::uint64_t, WALK_BESIDE_MAX>;

inline void NameBeside(WalkBeside& beside, std::uint64_t id)
{
    if (!id || std::find(beside.begin(), beside.end(), id) != beside.end())
        return;
    // Gone ones (0) go first, then the oldest
    auto const free = std::find(beside.begin(), beside.end(), 0);
    std::move((free == beside.end() ? beside.begin() : free) + 1, beside.end(),
              free == beside.end() ? beside.begin() : free);
    beside.back() = id;
}

enum class Opener : std::uint8_t
{
    Chosen,    // out of reach or sight: marked chosen, no call
    Executor,  // the order's held target of a kill: the executor's engagement
    Door,      // any other creature: the attack door
    Leave      // the order's held target of other work: no attack
};

inline bool Opens(float yards, bool sight)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkOpensUnseen)
        return yards <= OPEN_YARDS;
#endif
    return sight && yards <= OPEN_YARDS;
}

// orderHeld: the creature is the order's held target; orderKills: its work is a kill (the executor would engage it)
inline Opener OpenerOf(bool opens, bool orderHeld, bool orderKills, bool goal = false)
{
    // AU1: the walk's named goal is the caller's to pull; the walk never opens that fight
    if (goal)
    {
#ifdef STEERING_RULES_MUTANTS
        if (mutant != Mutant::WalkGoalOpens)
#endif
            return Opener::Leave;
    }
    if (orderHeld && !orderKills)
        return Opener::Leave;
    if (!opens)
        return Opener::Chosen;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkDoorForHeld)
        return Opener::Door;
#endif
    return orderHeld ? Opener::Executor : Opener::Door;
}

// The chosen creature and when it was chosen (0: none)
struct WalkChosen
{
    std::uint64_t id = 0;
    std::uint32_t sinceMs = 0;
};

// Marks the creature chosen; true when it was not the chosen one already (a creature chosen again keeps its time)
inline bool MarkChosen(WalkChosen& mark, std::uint64_t id, std::uint32_t nowMs)
{
    if (mark.id == id)
        return false;
    mark = {id, nowMs};
    return true;
}

enum class ChosenEnd : std::uint8_t
{
    Kept,
    Fight,    // the bot fights (this creature or another)
    Gone,     // dead, gone from the map or tapped by another
    OffWay,   // no longer with attention on the bot's way
    Untaken,  // no longer one the bot takes: answered as before (AT.17)
    Bound     // chosen for CHOSEN_MS
};

struct ChosenFacts
{
    bool fighting = false;
    bool gone = false;
    bool onWay = false;  // with attention and on the way the walk's choice looks along
    bool takes = false;  // the awareness picture's judgement: the bot takes it
};

// Whether the mark stays at nowMs (a millisecond clock that may wrap)
inline ChosenEnd KeepChosen(WalkChosen const& mark, ChosenFacts const& facts, std::uint32_t nowMs)
{
    if (facts.fighting)
        return ChosenEnd::Fight;
    if (facts.gone)
        return ChosenEnd::Gone;
    if (!facts.onWay)
        return ChosenEnd::OffWay;
    if (!facts.takes)
        return ChosenEnd::Untaken;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkChosenUnbound)
        return ChosenEnd::Kept;
#endif
    return nowMs - mark.sinceMs >= CHOSEN_MS ? ChosenEnd::Bound : ChosenEnd::Kept;
}

// The walk source's holds (AS18c): the bot kept at its spot under the keep-outs, while the walk's answer is a wait or a
// give-up that its walk has not taken yet (Steering::WalkBlocked)
enum class WalkHold : std::uint8_t
{
    None,
    Wait,
    Blocked
};

constexpr std::uint32_t BLOCKED_HOLD_MS = 3000;  // a walk takes the give-up at its next tick

// A walk that found no way round and that nobody hears (no record of its own) is let go at once (awareness-6 AY5,
// AY.6). The same end shut by the same creature once more stands this long: its next order would else fail many times a
// second
constexpr std::uint32_t REPEAT_MS = 2000;
constexpr float SAME_END_YARDS = 3.0f;

struct GivenUpWalk
{
    Point end;
    std::uint64_t creature = 0;  // the one the give-up names
};

// The last walk let go
struct ForgottenWalk
{
    std::uint32_t atMs = 0;  // 0: none
    GivenUpWalk walk;
};

// Who reads the give-up the layer holds the bot at: nobody (no record of the walk's own), its owner in the AI's next
// turn, or the owner did not ask in that turn
enum class GiveUpReader : std::uint8_t
{
    None,
    Awaited,
    Missed
};

// The AI's turn is over that began at give-up number `asked` (0: at none); `number`: the give-up held now. The layer
// cannot know whether the owner still keeps its record (dropped, its driver stopped, its trip without a leg), but one
// that does asks before it orders again: after a turn without the question the bot is let go (LetsGo), stopped and with
// no order. An owner that was kept from asking (another action's turn, scheduled work of its own) reads it at a later
// turn all the same, within BLOCKED_HOLD_MS. O(1)
inline void EndTurn(GiveUpReader& reader, std::uint32_t asked, std::uint32_t number)
{
    bool over = asked && asked == number;
#ifdef STEERING_RULES_MUTANTS
    over = (over || mutant == Mutant::TurnTakesNew) && mutant != Mutant::UnreadHeld;
#endif
    if (over && reader == GiveUpReader::Awaited)
        reader = GiveUpReader::Missed;
}

// Whether a walk at its give-up is let go at once; `last` notes it then. A heard one stands while its owner's turn to
// read it is still to come. O(1)
inline bool LetsGo(bool heard, GivenUpWalk const& walk, std::uint32_t nowMs, ForgottenWalk& last)
{
    bool forgets = !heard;
#ifdef STEERING_RULES_MUTANTS
    forgets = (forgets || mutant == Mutant::HeardForgotten) && mutant != Mutant::UnheardHeld;
#endif
    if (!forgets)
        return false;
    bool sameEnd = std::hypot(last.walk.end.x - walk.end.x, last.walk.end.y - walk.end.y) <= SAME_END_YARDS;
    bool sameCreature = last.walk.creature == walk.creature;
    bool soon = last.atMs && nowMs - last.atMs < REPEAT_MS;
#ifdef STEERING_RULES_MUTANTS
    sameEnd = sameEnd || mutant == Mutant::RepeatIsAnyEnd;
    sameCreature = sameCreature || mutant == Mutant::RepeatIsAnyCreature;
    soon = soon && mutant != Mutant::RepeatsAtOnce;
#endif
    if (soon && sameEnd && sameCreature)
        return false;
    last = {nowMs ? nowMs : 1, walk};
    return true;
}
}  // namespace SteeringRules

#undef STEERING_JUMP_WRONG

#endif
