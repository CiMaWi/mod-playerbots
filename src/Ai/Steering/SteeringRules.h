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

#ifdef STEERING_RULES_MUTANTS
#include <chrono>
#endif

// The steering layer's rule (INTERFACE.md §2-§6, §9): one movement for the next moment from ranked range entries.
// Game-free, std only, fixed arrays, for the selftest (tests/steering-rules-selftest.cpp). It writes no row and issues
// no order; its caller acts. Planar: height comes back from the ground only.
namespace SteeringRules
{
// Tuning values (INTERFACE.md §17)
constexpr std::size_t UNITS_MAX = 32;                      // the near picture's units
constexpr std::size_t LIST_MAX = 32;                       // the sources' entries
constexpr std::size_t ENTRIES_MAX = LIST_MAX + UNITS_MAX;  // with one default per unit
constexpr std::size_t RANKS_MAX = 24;                      // CF13b (FP5): 16 ranks, room for awareness-3's rows
constexpr std::size_t DIRECTIONS = 24;
constexpr std::size_t CANDIDATES = DIRECTIONS + 1;
constexpr std::size_t STANDING = DIRECTIONS;          // the candidate index of standing
constexpr std::size_t GROUND_TESTS_MAX = DIRECTIONS;  // all: invariant 2 then holds over every candidate
constexpr std::size_t INTERVALS = 6;
constexpr float HORIZON_SECONDS = 3.0f;
constexpr float INTERVAL_SECONDS = HORIZON_SECONDS / INTERVALS;
constexpr float STEP_SECONDS = 0.2f;
constexpr float ORDER_SECONDS = 0.5f;  // the order's stretch: 3.5 yd on foot
constexpr float AGGRO_MARGIN_YARDS = 3.0f;
// AT.5: a creature that cannot fly starts no fight past a height difference of 3 yd plus its combat distance, measured
// between the two bodies' edges (WorldObject::GetDistanceZ), so a unit's band holds both sizes too; a flyer's band
// and the default take every height
constexpr float NO_BAND_YARDS = 1.0e9f;
constexpr float SIGHT_LAPSE_SECONDS = 1.0f;    // a default keep-out lapses for sight only after this long out of sight
constexpr float THREAT_LAPSE_SECONDS = 20.0f;  // WP67a: ... and for a player, whom the bot remembers, after this long
constexpr float WAY_SIGHT_MOVE_YARDS = 1.0f;   // AT2a3: a way point nearer the bot's place than this is its place
constexpr std::uint32_t SIGHT_RECHECK_MS = 500;  // AT1b: the engine's sight of a unit answers the near fill this long
constexpr float RANK_TOLERANCE_YARDS = 0.25f;
constexpr float HOLD_YARDS = 1.0f;    // §6.5: how much worse the held last direction may be at a rank broken anyway
constexpr float KEPT_YARDS = 0.001f;  // a break this small is float noise: the entry is kept
constexpr float REACH_SLACK_YARDS = 0.01f;
constexpr float PROGRESS_YARDS = 0.5f;
constexpr std::uint32_t NO_PROGRESS_MS = 3000;
constexpr std::uint32_t LAPSE_CAP_MS = 5000;
// A fleeing bot (AS.39 to AS.41; INTERFACE.md §19.9)
constexpr std::size_t FLEE_INTERVALS = 2;  // its default keep-out is measured over the move's first second
constexpr float GAIN_TOLERANCE = 1e-3f;    // float noise: a direction gains on the filter when it leads away by more
constexpr float HOME_NEAR_YARDS = 0.1f;    // a chaser's home this near the bot gives the filter no direction
static_assert(FLEE_INTERVALS >= 1 && FLEE_INTERVALS <= INTERVALS, "the look-ahead is part of the horizon");

constexpr float TWO_PI = 6.28318531f;
constexpr std::uint8_t NO_DIRECTION = 0xFF;
constexpr std::int8_t NO_UNIT = -1;
constexpr std::uint8_t DEFAULT_SOURCE = 0xFF;  // the source value of the layer's own entries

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
    AttentionNearOnly,
    AttentionStill,
    AttentionAnySide,
    WalkOffWay,
    WalkRoundsTarget,
    WalkFightsOnWay,
    WalkUnknownTakes,
    WalkNoNet,
    WalkWaitsForStayer,
    WalkRoundBlind,
    WalkAnyEndFinal,
    WalkDryByLength,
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
    WalkTakeableProbe,
    WalkTakeableWaits,
    WalkPastNoGround,
    WalkPastFromBot,
    WalkPastThroughKeepOuts,
    WalkPastAnyCost,
    WalkPastForAll,
    WalkPastNoSpent,
    WalkPastNoStill,
    WalkRoundsAgain,
    WalkPastAimsAhead,
    WalkPastToAhead,
    WalkPastClearsAhead,
    WalkOpensUnseen,
    WalkChosenUnbound,
    WalkDoorForHeld,
    WalkPieceFinal,
    WalkPastFirstPoint,
    WalkOrderEndOnly,
    WalkPastNoReplan,
    WalkPastReplansAgain,
    WalkGoalOpens,
    WalkGoalNoLapse,
    FightRefuses,
    OrderRefused,    // SteeringSourceRules.h: a hide refuses an order
    OrderIsNoWalk,   // SteeringSourceRules.h: only Raw::Move counts as a walk
    HideUnderReach,  // the rank table: StandHide and FightReach swapped (the selftest's)
    NoCloseWay,
    CloseWayFirst,
    GroundAskedOnce,      // GroundAgain: a walk that goes nowhere is not asked again
    GroundNotWalkedBack,  // GroundAgain: an answer from beyond a real edge counts
    EveryEntryLate        // VP28: a keep-out has the chased unit late as well
};

inline Mutant mutant = Mutant::None;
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

inline Point Direction(std::size_t candidate)
{
    if (candidate >= DIRECTIONS)
        return {};
    return {DirectionCos(candidate), DirectionCos(candidate + 18)};
}

inline float DirectionAngle(std::size_t candidate) { return static_cast<float>(candidate) * (TWO_PI / DIRECTIONS); }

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
#ifdef STEERING_RULES_MUTANTS
    float lastX = 0.0f;
    float lastY = 0.0f;
#endif
};

// A creature that targets or fights the bot: the fight has begun, and the fight's rules own it (AS.32)
inline bool Fights(Unit const& unit) { return unit.targetsBot || unit.state == UnitState::FightsBot; }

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

// DefaultRank and DefaultDrop are a source's override of the layer's default for the unit it names (§4). AwayFrom
// states that the bot flees (AS.39 to AS.41, §19.9): its point is the home of a creature that fights the bot, its unit
// an enemy player to get away from (world PvP WP63); it has no range and measures nothing
enum class Kind : std::uint8_t
{
    FartherThan,
    Within,
    DefaultRank,
    DefaultDrop,
    AwayFrom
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
    // A within of a point the bot walks straight up to (VP14a, CloseWay). Without it the bot rests up to 1.9 yd from
    // any point, whatever the range: every other order is ORDER_SECONDS long, in one of the DIRECTIONS
    bool close = false;
    // VP28: an entry on the unit the bot chases takes it from Input::chased, where the bot saw it a moment ago
    bool late = false;
    std::uint32_t endsAtMs = 0;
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
// re-ranks it. For a fleeing bot (AS.41): the reach without the margin, the pet's distance kept, measured over the
// move's first second; a creature marked as casting counts as entered to its centre.
inline std::size_t AddDefaults(Unit const* units, std::size_t unitCount, Entry const* list, std::size_t listCount,
                               std::uint8_t defaultRank, float petYards, bool flees, Entry* out, std::size_t outMax)
{
#ifdef STEERING_RULES_MUTANTS
    flees = flees && mutant != Mutant::KeepOutAheadWithMargin;
#endif
    std::size_t added = 0;
    for (std::size_t u = 0; u < unitCount && added < outMax; ++u)
    {
        Unit const& unit = units[u];
        if (unit.side != Side::Enemy || unit.aggroReach <= 0.0f || Fights(unit) || !InBandAndSight(unit))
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
        std::uint8_t rank = defaultRank;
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
        }
        if (dropped && !reranked)
            continue;
        Entry& made = out[added++];
        made = Entry{};
        made.kind = Kind::FartherThan;
        made.range = unit.aggroReach + (flees ? 0.0f : AGGRO_MARGIN_YARDS) + std::max(0.0f, petYards);
        made.rank = rank;
        made.source = DEFAULT_SOURCE;
        if (flees)
        {
            made.intervals = FLEE_INTERVALS;
            made.whole = unit.attacksFromRange;
        }
        made.anchor = Anchor::Unit;
        made.unitId = unit.id;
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
};

// What the rule keeps between steps; the caller hands it back in
struct Memory
{
    bool started = false;
    std::uint8_t lastDirection = NO_DIRECTION;
    bool broken = false;  // the no-progress clock: the highest broken rank, its depth, when it last improved
    std::uint8_t worstRank = 0;
    float refDepth = 0.0f;
    std::uint32_t improvedAtMs = 0;
    std::uint32_t pushedAtMs = 0;  // the last step a keep-out narrowed the choice (the report's quiet)
};

struct Input
{
    Bot bot;
    Unit const* units = nullptr;
    std::size_t unitCount = 0;
    Unit const* chased = nullptr;    // VP28: one of the units as a late entry has it; every other entry has it as it is
    Entry const* entries = nullptr;  // the list, lapsed by the caller
    std::size_t entryCount = 0;
    std::uint8_t defaultRank = 0;  // set it to Steering::Rank::DefaultKeepOut: 0 is the top rank
    Memory memory;
    std::uint32_t nowMs = 0;
};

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
struct Prepared
{
    Bot bot;
    Unit const* units = nullptr;
    std::size_t unitCount = 0;
    Unit const* chased = nullptr;
    std::array<Entry, ENTRIES_MAX> entries{};  // the list, then the defaults; the report's order
    std::size_t entryCount = 0;
    std::size_t listCount = 0;
    std::array<std::int8_t, ENTRIES_MAX> unitOf{};
    std::array<Point, ENTRIES_MAX> offsets{};
    std::array<bool, ENTRIES_MAX> measured{};  // a range entry whose anchor is in the picture
    std::array<std::uint8_t, ENTRIES_MAX> byRank{};
    std::array<std::uint8_t, RANKS_MAX + 1> rankStart{};
    std::array<std::uint8_t, RANKS_MAX> ranks{};  // the ranks that hold a measured entry, highest first
    std::size_t rankCount = 0;
    std::array<bool, RANKS_MAX> keepOutRank{};
    bool canMove = false;
    float yards = 0.0f;  // the order's stretch
    bool flees = false;  // a source states that the bot flees: an AwayFrom entry (AS.39)
    Point away;          // the filter (AS.40): the sum of the unit vectors from the points it flees from to the bot
    std::array<bool, DIRECTIONS> gains{};  // the directions along which the sum of the distances from the homes grows
    std::array<bool, ENTRIES_MAX> neutral{};  // a fleeing bot's within whose point lies on no gaining heading (AS.47)
};

// The unit an entry is anchored on, as that entry has it (VP28)
inline Unit const& UnitOfEntry(Prepared const& p, std::size_t e)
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
// picture has it now, one the picture lacks at the entry's place, where its source last saw it
inline void PrepareFilter(Prepared& p)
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
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        p.gains[c] = p.flees && Dot(Direction(c), p.away) > GAIN_TOLERANCE;
}

inline void Prepare(Input const& in, Prepared& p)
{
    p.bot = in.bot;
    p.units = in.units;
    p.unitCount = in.units ? std::min(in.unitCount, UNITS_MAX) : 0;
    p.chased = in.chased;
    p.listCount = in.entries ? std::min(in.entryCount, LIST_MAX) : 0;
    std::copy_n(in.entries, p.listCount, p.entries.begin());
    PrepareFilter(p);
    p.entryCount =
        p.listCount + AddDefaults(p.units, p.unitCount, p.entries.data(), p.listCount, in.defaultRank, in.bot.petYards,
                                  p.flees, p.entries.data() + p.listCount, ENTRIES_MAX - p.listCount);
    p.canMove = in.bot.canMove && !in.bot.carried && in.bot.speed > 0.0f;
    p.yards = in.bot.speed * ORDER_SECONDS;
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
                p.offsets[e] = {c * entry.x - s * entry.y, s * entry.x + c * entry.y};
            }
        }
        p.measured[e] = true;
        // AS.47: a within draws a fleeing bot only towards a point on a gaining heading; else it is equal for every
        // option at its rank, measured and reported as before. Where the filter's vector vanishes no point gains
        p.neutral[e] = false;
        if (p.flees && entry.kind == Kind::Within)
        {
            Point at{entry.x, entry.y};
            if (entry.anchor != Anchor::Point)
            {
                Unit const& unit = UnitOfEntry(p, e);
                at = {unit.x, unit.y};
                if (entry.anchor == Anchor::Offset)
                    at = Add(at, p.offsets[e]);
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

// A direction's stops (§6.3 as built): the bot moves along it for k of the horizon's intervals, then stands. Every
// (direction, stop) and standing is one option of the narrowing, so a direction is worth its best stop.
constexpr std::size_t STOPS = INTERVALS;
constexpr std::size_t OPTIONS = DIRECTIONS * STOPS + 1;
constexpr std::size_t STANDING_OPTION = OPTIONS - 1;
static_assert(OPTIONS <= 256, "an option is held in a byte");

inline std::size_t CandidateOf(std::size_t option) { return option == STANDING_OPTION ? STANDING : option / STOPS; }

// The bot's places at the ends of the horizon's intervals: along a candidate for `stop` intervals, then standing
inline void BotTrack(Bot const& bot, std::size_t candidate, Point* track, std::size_t stop = INTERVALS)
{
    Point const velocity = Scale(Direction(candidate), bot.speed);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        track[k] = Add(Point{bot.x, bot.y}, Scale(velocity, static_cast<float>(std::min(k, stop)) * INTERVAL_SECONDS));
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
inline bool AnchorChases(Entry const& entry, Unit const& unit, Point bot)
{
    if (!Chases(unit))
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WaitsForAnyChaser)
        return true;
#endif
    if (entry.kind != Kind::Within)
        return true;
    Point const way = Sub(bot, Point{unit.x, unit.y});
    Point const velocity = Velocity(unit);
    return unit.moving && Dot(way, velocity) > CLOSING_COS * Length(way) * Length(velocity);
}

// A unit's predicted places (§6.2): along its velocity, or, when it targets the bot, closing on the bot's predicted
// place at its allowed speed and stopping where its chase ends (invariant 6). Not at its strike reach: the engine's
// chaser comes on to its hitboxes, so a keep-out of the strike reach would never look broken (AS5d's hold-range)
inline void UnitTrack(Unit const& unit, Point const* bot, Point* track, bool chases)
{
    track[0] = {unit.x, unit.y};
    if (chases)
    {
        float const stride = unit.allowedSpeed * INTERVAL_SECONDS;
        for (std::size_t k = 1; k <= INTERVALS; ++k)
        {
            Point const to = Sub(bot[k], track[k - 1]);
            float const distance = Length(to);
            float const step = std::min(stride, std::max(0.0f, distance - unit.closesTo));
            track[k] = distance > 0.0f ? Add(track[k - 1], Scale(to, step / distance)) : track[k - 1];
        }
        return;
    }
    Point const velocity = Velocity(unit);
    for (std::size_t k = 1; k <= INTERVALS; ++k)
        track[k] = Add(track[0], Scale(velocity, static_cast<float>(k) * INTERVAL_SECONDS));
}

inline void UnitTrack(Unit const& unit, Point const* bot, Point* track)
{
    UnitTrack(unit, bot, track, Chases(unit));
}

inline void AnchorTrack(Prepared const& p, std::size_t e, Point const* bot, Point* track)
{
    Entry const& entry = p.entries[e];
    if (entry.anchor == Anchor::Point)
    {
        for (std::size_t k = 0; k <= INTERVALS; ++k)
            track[k] = {entry.x, entry.y};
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

// The nearest the anchor comes to the bot while both move straight from a to b (relative places)
inline float SegmentMin(Point a, Point b)
{
    Point const d = Sub(b, a);
    float const length2 = Dot(d, d);
    float const t = length2 > 0.0f ? std::clamp(-Dot(a, d) / length2, 0.0f, 1.0f) : 0.0f;
    return Length(Add(a, Scale(d, t)));
}

// A keep-out's distance in one interval: its end, or the closest approach inside it when that is nearer. The start
// is the previous interval's end, so a bot inside a disc that leaves it at once counts only what it still lacks
inline float SegmentKeepOut(Point a, Point b)
{
    Point const d = Sub(b, a);
    float const length2 = Dot(d, d);
    float const t = length2 > 0.0f ? -Dot(a, d) / length2 : 0.0f;
    return t > 0.0f && t < 1.0f ? Length(Add(a, Scale(d, t))) : Length(b);
}

// One interval's depth of an entry, from the anchor's place relative to the bot at the interval's start (a) and end
// (b). A keep-out counts its nearest point after the start, so a pass through a disc between two samples is seen and
// a bot inside one mends it by leaving soonest; a within counts its farthest point, so it counts as soon as it would
// break.
inline float Term(Entry const& entry, Point a, Point b)
{
    if (entry.kind == Kind::Within)
        return std::max(0.0f, std::max(Length(a), Length(b)) - entry.range);
    float const nearest = SegmentKeepOut(a, b);
    if (entry.whole)
        return nearest < entry.range ? entry.range : 0.0f;
    return std::max(0.0f, entry.range - nearest);
}

// The measure (§6.3, as built): the mean of the interval depths over the horizon, along a bot track that may stop; a
// farther than of fewer intervals (a fleeing bot's default, AS.41) over the first of them
inline float Break(Entry const& entry, Point const* anchor, Point const* bot)
{
    std::size_t const intervals =
        entry.kind == Kind::FartherThan ? std::clamp<std::size_t>(entry.intervals, 1, INTERVALS) : INTERVALS;
    float sum = 0.0f;
    for (std::size_t k = 1; k <= intervals; ++k)
        sum += Term(entry, Sub(anchor[k - 1], bot[k - 1]), Sub(anchor[k], bot[k]));
    return sum / static_cast<float>(intervals);
}

// One rank's break for a candidate that stops after `stop` intervals: the sum of its entries' breaks. A keep-out is
// measured on the whole move, whatever the stop, so the bot does not walk into a corner it could only stop in; a
// within on the move that stops. Computed on its own, track by track; the rule computes the same numbers for every
// stop at once (StopBreaks).
inline float RankBreak(Prepared const& p, std::size_t candidate, std::size_t rank, std::size_t stop = INTERVALS)
{
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    float sum = 0.0f;
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        if (p.neutral[p.byRank[i]])
            continue;  // equal for every option (AS.47)
        Entry const& entry = p.entries[p.byRank[i]];
        BotTrack(p.bot, candidate, bot.data(), entry.kind == Kind::Within ? stop : INTERVALS);
        AnchorTrack(p, p.byRank[i], bot.data(), anchor.data());
        sum += Break(entry, anchor.data(), bot.data());
    }
    return sum;
}

// One rank's breaks for every stop of a candidate (out[s - 1] for stop s). A keep-out, and standing, has one value
// for every stop. For a within, an anchor that does not chase moves the same for every stop, so the moving
// intervals are shared and only the standing tail is added per stop; a chaser follows the bot's stop, so its track is
// played per stop.
inline void StopBreaks(Prepared const& p, std::size_t candidate, std::size_t rank, float* out)
{
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    BotTrack(p.bot, candidate, bot.data());
    std::fill_n(out, STOPS, 0.0f);
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        std::size_t const e = p.byRank[i];
        if (p.neutral[e])
            continue;  // equal for every option (AS.47)
        Entry const& entry = p.entries[e];
        if (candidate == STANDING || entry.kind != Kind::Within)
        {
            AnchorTrack(p, e, bot.data(), anchor.data());
            float const value = Break(entry, anchor.data(), bot.data());
            for (std::size_t s = 0; s < STOPS; ++s)
                out[s] += value;
            continue;
        }
        if (entry.anchor != Anchor::Point && AnchorChases(entry, UnitOfEntry(p, e), bot[0]))
        {
            std::array<Point, INTERVALS + 1> stopped;
            for (std::size_t s = 1; s <= STOPS; ++s)
            {
                BotTrack(p.bot, candidate, stopped.data(), s);
                AnchorTrack(p, e, stopped.data(), anchor.data());
                out[s - 1] += Break(entry, anchor.data(), stopped.data());
            }
            continue;
        }
        AnchorTrack(p, e, bot.data(), anchor.data());
        float moving = 0.0f;
        for (std::size_t s = 1; s <= STOPS; ++s)
        {
            moving += Term(entry, Sub(anchor[s - 1], bot[s - 1]), Sub(anchor[s], bot[s]));
            float sum = moving;
            for (std::size_t k = s + 1; k <= INTERVALS; ++k)
                sum += Term(entry, Sub(anchor[k - 1], bot[s]), Sub(anchor[k], bot[s]));
            out[s - 1] += sum / static_cast<float>(INTERVALS);
        }
    }
}

enum class Move : std::uint8_t
{
    None,  // no order: the list is empty, the bot cannot move, it stands on no ground, or it flees and has no way
    Stand,
    Go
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
    float angle = 0.0f;
    float yards = 0.0f;  // the order's stretch, passed in full by the ground
    float endX = 0.0f;   // the end the ground returned, with its height
    float endY = 0.0f;
    float endZ = 0.0f;
    bool last = false;  // a close within's last stretch: it ends at the point, so a longer order gives way to it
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

struct Output
{
    Decision decision;
    Report report;
    Memory memory;
    Prepared prepared;
    std::uint32_t groundTests = 0;
    std::uint32_t refused = 0;
    std::uint32_t measured = 0;  // rank breaks computed
};

// The breaks two candidates may differ by and be equal at a rank: the tolerance, but no more than the best break
// itself, so a rank some candidate keeps is kept, and the limit has no jump where the best reaches zero
inline float Tolerance(float best) { return std::max(KEPT_YARDS, std::min(RANK_TOLERANCE_YARDS, best)); }

// Keeps the candidates equal to the best at this rank
template <typename Value>
std::size_t Keep(std::array<std::uint8_t, OPTIONS>& set, std::size_t count, Value&& value)
{
    float best = std::numeric_limits<float>::max();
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
template <typename BreakAt>
std::size_t Narrow(Prepared const& p, std::array<std::uint8_t, OPTIONS>& set, std::size_t count, BreakAt& breakAt,
                   bool& pushed)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::RanksSummed)
        return Keep(set, count,
                    [&](std::size_t c)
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
        count = Keep(set, count, [&](std::size_t c) { return breakAt(c, rank); });
    }
    return count;
}

// §6.5 among the options left: standing if it is one of them; else the smallest turn from the last direction (none
// for the last direction itself; from the facing when the bot stood); else the lowest index. A direction is one of
// them when any of its stops is. The hold (`Holds`) is asked first.
inline std::size_t Tie(std::array<std::uint8_t, OPTIONS> const& set, std::size_t count, std::uint8_t last, float facing)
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
    float const from = last != NO_DIRECTION ? DirectionAngle(last) : facing;
    std::size_t best = CandidateOf(set[0]);
    float bestTurn = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < count; ++i)
    {
        std::size_t const candidate = CandidateOf(set[i]);
        float const turn = std::fabs(std::remainder(DirectionAngle(candidate) - from, TWO_PI));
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
template <typename BreakAt>
bool Holds(Prepared const& p, std::array<std::uint8_t, OPTIONS> set, std::size_t count, std::size_t last,
           BreakAt& breakAt)
{
    std::array<std::uint8_t, STOPS> held{};
    std::size_t heldCount = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (CandidateOf(set[i]) == last)
            held[heldCount++] = set[i];
    for (std::size_t i = 0; i < p.rankCount && heldCount; ++i)
    {
        std::size_t const rank = p.ranks[i];
        float best = std::numeric_limits<float>::max();
        for (std::size_t j = 0; j < count; ++j)
            best = std::min(best, breakAt(set[j], rank));
        float margin = best > KEPT_YARDS ? HOLD_YARDS : Tolerance(best);
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::HoldAtKeptRank)
            margin = HOLD_YARDS;
#endif
        std::size_t kept = 0;
        for (std::size_t j = 0; j < heldCount; ++j)
            if (breakAt(held[j], rank) <= best + margin)
                held[kept++] = held[j];
        heldCount = kept;
        count = Keep(set, count, [&](std::size_t c) { return breakAt(c, rank); });
    }
    return heldCount > 0;
}

// A close within's own way (VP14a): straight to its point, and no farther. The bot's places on it, ORDER_SECONDS apart
inline void CloseTrack(Prepared const& p, Entry const& close, Point* track)
{
    Point const at{p.bot.x, p.bot.y};
    Point const to = Sub(Point{close.x, close.y}, at);
    float const yards = Length(to);
    for (std::size_t k = 0; k <= INTERVALS; ++k)
        track[k] = Add(at, Scale(to, std::min(1.0f, static_cast<float>(k) * p.yards / yards)));
}

// The close within of the highest rank that is broken, if its own way leaves no rank above it worse off than the pick
// does; NO_UNIT for none. Its own rank it always serves best: no direction leads straighter to the point, and every
// other order runs past it
template <typename BreakAt>
std::int8_t CloseWay(Prepared const& p, std::size_t pick, BreakAt& breakAt)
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
            Length(Sub(Point{entry.x, entry.y}, Point{p.bot.x, p.bot.y})) > entry.range + KEPT_YARDS)
            close = static_cast<std::int8_t>(p.byRank[i]);
    }
    if (close == NO_UNIT)
        return close;
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    CloseTrack(p, p.entries[close], bot.data());
    for (std::size_t r = 0; r < p.entries[close].rank; ++r)
    {
        if (p.rankStart[r] == p.rankStart[r + 1])
            continue;
        float best = breakAt(pick == STANDING ? STANDING_OPTION : pick * STOPS, r);
        for (std::size_t s = 1; s < STOPS && pick != STANDING; ++s)
            best = std::min(best, breakAt(pick * STOPS + s, r));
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
inline float DepthInLastWorld(Entry const& entry, float depth)
{
    MutantWorld const& last = mutantLastWorld;
    if (!last.has)
        return depth;
    Point at{entry.x, entry.y};
    if (entry.anchor != Anchor::Point)
    {
        std::size_t u = 0;
        while (u < last.unitCount && last.units[u].id != entry.unitId)
            ++u;
        if (u == last.unitCount)
            return depth;
        at = {last.units[u].x, last.units[u].y};
    }
    return Depth(entry, Length(Sub(at, Point{last.bot.x, last.bot.y})));
}
#endif

// One step's decision, report and memory (§6, §9). `ground(angle, yards)` returns a GroundAnswer; it is asked in the
// order of preference, only for what is about to be ordered, until one passes.
template <typename GroundTest>
Output Decide(Input const& in, GroundTest&& ground)
{
    Output out;
    std::uint32_t now = in.nowMs;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::ReadsTime)
        now = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
#endif
    if (!in.entryCount)
        return out;
    Prepared& p = out.prepared;
    Prepare(in, p);

    // A candidate's breaks at a rank, for all its stops at once, computed when an option of it first needs them
    std::array<std::array<std::array<float, STOPS>, RANKS_MAX>, CANDIDATES> cache;
    static_assert(RANKS_MAX <= 32, "a computed rank is a bit of its candidate's word");
    std::array<std::uint32_t, CANDIDATES> cached{};
    auto breakAt = [&](std::size_t option, std::size_t rank)
    {
        std::size_t const candidate = CandidateOf(option);
        std::uint32_t const bit = 1u << rank;
        if (!(cached[candidate] & bit))
        {
            StopBreaks(p, candidate, rank, cache[candidate][rank].data());
            cached[candidate] |= bit;
            ++out.measured;
        }
        return cache[candidate][rank][option == STANDING_OPTION ? 0 : option % STOPS];
    };

    std::array<bool, CANDIDATES> refused{};
    std::array<bool, CANDIDATES> passed{};
    std::array<GroundAnswer, CANDIDATES> answers{};
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::GroundPerCandidate && p.canMove)
        for (std::size_t c = 0; c < DIRECTIONS; ++c)
        {
            answers[c] = ground(DirectionAngle(c), p.yards);
            ++out.groundTests;
            passed[c] = Passes(answers[c], p.yards);
            refused[c] = !passed[c];
        }
#endif
    std::size_t pick = STANDING;
    bool pushed = false;
    bool noGround = false;
    bool noWay = false;
    std::array<std::uint8_t, OPTIONS> set{};
    for (;;)
    {
        std::size_t count = 0;
        if (p.canMove)
        {
            // A fleeing bot (AS.40): the directions that gain on the filter, or every one where the ground left none
            bool gaining = false;
            for (std::size_t c = 0; c < DIRECTIONS && !gaining; ++c)
                gaining = p.gains[c] && !refused[c];
            for (std::size_t c = 0; c < DIRECTIONS; ++c)
                if (!refused[c] && (!gaining || p.gains[c]))
                    for (std::size_t s = 0; s < STOPS; ++s)
                        set[count++] = static_cast<std::uint8_t>(c * STOPS + s);
        }
        // Standing is no option for a fleeing bot (AS.39)
        bool standing = !p.flees;
#ifdef STEERING_RULES_MUTANTS
        standing = standing || mutant == Mutant::StandingWinsTie;
#endif
        if (standing)
            set[count++] = static_cast<std::uint8_t>(STANDING_OPTION);
        if (!count)
        {
            noWay = p.canMove;
            pick = STANDING;
            break;
        }
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::AwayAboveKeepOuts && p.flees)
            count = Keep(set, count, [&](std::size_t o)
                         { return -Dot(Direction(CandidateOf(o)), p.away) * p.bot.speed * HORIZON_SECONDS; });
#endif
        std::array<std::uint8_t, OPTIONS> const start = set;
        std::size_t const startCount = count;
        count = Narrow(p, set, count, breakAt, pushed);
        std::uint8_t const last = in.memory.lastDirection;
        pick = Tie(set, count, last, in.bot.facing);
        bool hold = pick != STANDING && last != NO_DIRECTION && pick != last && !refused[last];
#ifdef STEERING_RULES_MUTANTS
        hold = hold && mutant != Mutant::TiesByOrder;
#endif
        if (hold && Holds(p, start, startCount, last, breakAt))
            pick = last;
        if (pick == STANDING || passed[pick])
            break;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::NoGround)
        {
            Point const end = Add(Point{p.bot.x, p.bot.y}, Scale(Direction(pick), p.yards));
            answers[pick] = GroundAnswer{Ground::Floor, p.yards, end.x, end.y, 0.0f};
            break;
        }
#endif
        if (out.groundTests >= GROUND_TESTS_MAX)
        {
            noWay = p.flees;
            pick = STANDING;
            break;
        }
        answers[pick] = ground(DirectionAngle(pick), p.yards);
        ++out.groundTests;
        if (answers[pick].status == Ground::NoFloor)
        {
            noGround = true;
            pick = STANDING;
            break;
        }
        if (Passes(answers[pick], p.yards))
            break;
        refused[pick] = true;
        ++out.refused;
    }

    Decision& d = out.decision;
    std::int8_t close = NO_UNIT;
    // A fleeing bot goes it too (WP63: the next point of its way round), also where no direction has its whole stretch:
    // one test more
    if (p.canMove && !noGround && (p.flees || out.groundTests < GROUND_TESTS_MAX))
        close = CloseWay(p, pick, breakAt);
    if (close != NO_UNIT)
    {
        Point const to = Sub(Point{p.entries[close].x, p.entries[close].y}, Point{p.bot.x, p.bot.y});
        float const angle = std::fmod(std::atan2(to.y, to.x) + TWO_PI, TWO_PI);
        bool const last = Length(to) < p.yards;
        float const yards = last ? Length(to) : p.yards;
        GroundAnswer const answer = ground(angle, yards);
        ++out.groundTests;
        // The floor's edge may cut the end of the last stretch short
        if (Passes(answer, last ? yards - RANK_TOLERANCE_YARDS : yards) && answer.reached > REACH_SLACK_YARDS)
        {
            d.move = Move::Go;
            d.candidate = static_cast<std::uint8_t>(std::lround(angle / (TWO_PI / DIRECTIONS)) % DIRECTIONS);
            d.angle = angle;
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
        d.angle = DirectionAngle(pick);
        d.yards = p.yards;
        d.endX = answers[pick].endX;
        d.endY = answers[pick].endY;
        d.endZ = answers[pick].endZ;
    }

    // The report (§9), from the world handed in and the decided movement
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> anchor;
    BotTrack(p.bot, pick, bot.data());
    if (close != NO_UNIT)
        CloseTrack(p, p.entries[close], bot.data());
    std::array<float, ENTRIES_MAX> depthNow{};
    bool held = true;
    bool anyBroken = false;
    std::uint8_t worst = 0;
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        EntryReport& r = out.report.entries[e];
        if (entry.kind == Kind::DefaultRank || entry.kind == Kind::DefaultDrop || entry.kind == Kind::AwayFrom)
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
        float depth = Depth(entry, Length(Sub(anchor[0], bot[0])));
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::LastWorld)
            depth = DepthInLastWorld(entry, depth);
#endif
        depthNow[e] = depth;
        // A fresh creature the decided step enters (AS27b): the order's stretch is the track's first interval
        if (d.move == Move::Go && entry.source == DEFAULT_SOURCE && entry.kind == Kind::FartherThan &&
            entry.anchor == Anchor::Unit && out.report.enteredCount < ENTERED_MAX)
        {
            float const nearest = SegmentMin(Sub(anchor[0], bot[0]), Sub(anchor[1], bot[1]));
            if (entry.range - nearest > KEPT_YARDS)
                out.report.entered[out.report.enteredCount++] =
                    Entered{entry.unitId, nearest, p.units[p.unitOf[e]].attacksFromRange};
        }
        if (depth > KEPT_YARDS)
        {
            r.state = EntryState::Broken;
            r.yards = depth;
            r.closing = Depth(entry, Length(Sub(anchor[1], bot[1]))) < depth;
            if (!anyBroken || entry.rank < worst)
                worst = entry.rank;
            anyBroken = true;
        }
        else
            for (std::size_t k = 1; k <= INTERVALS; ++k)
            {
                Point const a = Sub(anchor[k - 1], bot[k - 1]);
                Point const b = Sub(anchor[k], bot[k]);
                bool const within = entry.kind == Kind::Within;
                float const beyond =
                    within ? std::max(Length(a), Length(b)) - entry.range : entry.range - SegmentMin(a, b);
                if (beyond <= KEPT_YARDS)
                    continue;
                // The first crossing of the range in this interval: |a + s (b - a)| = range
                Point const ab = Sub(b, a);
                float const qa = Dot(ab, ab);
                float const qb = 2.0f * Dot(a, ab);
                float const qc = Dot(a, a) - entry.range * entry.range;
                float const disc = qb * qb - 4.0f * qa * qc;
                float s = 0.0f;
                if (qa > 1e-9f && disc >= 0.0f)
                    s = std::clamp((-qb + (within ? 1.0f : -1.0f) * std::sqrt(disc)) / (2.0f * qa), 0.0f, 1.0f);
                r.state = EntryState::BreaksIn;
                r.seconds = (static_cast<float>(k - 1) + s) * INTERVAL_SECONDS;
                break;
            }
        held = held && r.state == EntryState::Holds;
    }
    float worstDepth = 0.0f;
    if (anyBroken)
        for (std::size_t e = 0; e < p.entryCount; ++e)
            if (p.measured[e] && out.report.entries[e].state == EntryState::Broken && p.entries[e].rank == worst)
                worstDepth += depthNow[e];

    // The no-progress and quiet clocks, on the time handed in (§9; invariants 8 and 11)
    Memory& m = out.memory;
    m = in.memory;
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
    m.lastDirection = d.move == Move::Go ? d.candidate : NO_DIRECTION;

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
    else if (pick == STANDING && out.refused > 0 && close == NO_UNIT)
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

// The wobble row (AS.23; invariant 4's measure, which the selftest checks against its own): the move of a step as one
// value, a direction, STANDING, or NO_DIRECTION for no order; NO_MOVE_YET before the first step
constexpr std::uint8_t NO_MOVE_YET = 0xFE;
static_assert(TWO_PI / DIRECTIONS > 7.5f * TWO_PI / 360.0f, "two directions are more than 7.5 degrees apart");

inline std::uint8_t MoveOf(Decision const& decision)
{
    if (decision.move == Move::None)
        return NO_DIRECTION;
    return decision.move == Move::Stand ? static_cast<std::uint8_t>(STANDING) : decision.candidate;
}

// Two moves apart: two directions more than 7.5 degrees apart, which with 24 directions is any two; standing and no
// order are values of their own
inline bool MovesApart(std::uint8_t a, std::uint8_t b) { return a != b; }

// The moves went A, B, then back to A, and the ground did not force the return: it refused B at this step, or A at the
// step before (the bits of the directions whose ground test did not pass)
inline bool Wobbles(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint32_t refusedBefore,
                    std::uint32_t refusedNow)
{
    if (a == NO_MOVE_YET || b == NO_MOVE_YET || !MovesApart(a, b) || MovesApart(a, c))
        return false;
    bool const forced = (b < DIRECTIONS && (refusedNow & (1u << b))) || (c < DIRECTIONS && (refusedBefore & (1u << c)));
    return !forced;
}

constexpr std::size_t WOBBLE_TEXT_MAX = 480;  // the row's text with its end, cut to fit

struct WobbleCut
{
    std::size_t length = 0;
    std::size_t written = 0;  // entries in the text
    std::size_t cut = 0;      // entries cut, lowest rank first
};

// The wobble row's text, enough to draw the step again (AS26): `wobble <A> <B> <C> f<facing>` (degrees; `s` standing,
// `-` no order), ` w<degrees>:<yards>` for each direction the ground refused with the yards it reached, then
// `; h <x>/<y>` for each chaser's home a fleeing bot runs from (AwayFrom, its place from the bot's; AS27b), then
// `; <rank><o|i> <x>/<y> r<range>` for each measured entry, highest rank first: `o` farther than, `i` within, its
// anchor's place from the bot's, a moving unit's ` v<x>/<y>` (yards a second) and ` c` when it chases the bot. What
// does not fit is cut by rank, lowest first, and ends the text as ` +<count>`. No comma: it is the row's separator
inline WobbleCut WobbleText(char* out, std::size_t cap, std::uint8_t a, std::uint8_t b, std::uint8_t c,
                            Prepared const& p, std::uint32_t refused, float const* reached)
{
    constexpr std::size_t END_ROOM = 8;  // " +<count>"
    WobbleCut made;
    if (!out || cap < 2 * END_ROOM)
        return made;
    out[0] = '\0';
    auto move = [](char* text, std::size_t size, std::uint8_t value)
    {
        if (value < DIRECTIONS)
            std::snprintf(text, size, "%u", static_cast<unsigned>(value) * 360u / static_cast<unsigned>(DIRECTIONS));
        else
            std::snprintf(text, size, "%s", value == STANDING ? "s" : "-");
    };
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
    move(moves[0].data(), moves[0].size(), a);
    move(moves[1].data(), moves[1].size(), b);
    move(moves[2].data(), moves[2].size(), c);
    std::array<char, 96> part{};
    float const facing = std::remainder(p.bot.facing, TWO_PI) * 360.0f / TWO_PI;
    std::snprintf(part.data(), part.size(), "wobble %s %s %s f%.0f", moves[0].data(), moves[1].data(), moves[2].data(),
                  facing < 0.0f ? facing + 360.0f : facing);
    add(part.data());
    for (std::size_t k = 0; k < DIRECTIONS; ++k)
        if (refused & (1u << k))
        {
            std::snprintf(part.data(), part.size(), " w%u:%.1f",
                          static_cast<unsigned>(k) * 360u / static_cast<unsigned>(DIRECTIONS),
                          reached ? reached[k] : 0.0f);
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
    for (std::size_t i = 0; i < measured && !made.cut; ++i)
    {
        std::size_t const e = p.byRank[i];
        Entry const& entry = p.entries[e];
        Point place{entry.x, entry.y};
        Point velocity{};
        bool chases = false;
        if (entry.anchor != Anchor::Point)
        {
            Unit const& unit = UnitOfEntry(p, e);
            place = {unit.x, unit.y};
            if (entry.anchor == Anchor::Offset)
                place = Add(place, p.offsets[e]);
            velocity = Velocity(unit);
            chases = AnchorChases(entry, unit, Point{p.bot.x, p.bot.y});
        }
        int size = std::snprintf(part.data(), part.size(), "; %u%c %.1f/%.1f r%.1f", static_cast<unsigned>(entry.rank),
                                 entry.kind == Kind::FartherThan ? 'o' : 'i', place.x - p.bot.x, place.y - p.bot.y,
                                 entry.range);
        if (size > 0 && (velocity.x != 0.0f || velocity.y != 0.0f))
            size += std::snprintf(part.data() + size, part.size() - static_cast<std::size_t>(size), " v%.1f/%.1f",
                                  velocity.x, velocity.y);
        if (size > 0 && chases)
            std::snprintf(part.data() + size, part.size() - static_cast<std::size_t>(size), " c");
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

// What arms the watch at a raw order and keeps it armed at its step. AS15 (AS.56): a recovering bot is watched standing
// or not; through the combat flag while its recovery runs (a reset's end can come before the core's last reference
// ends; a fight that begins ends the recovery), while the flag is down when only its sickness keeps it recovering
struct WatchIn
{
    bool moves = false;     // the order moves the bot (a turn only while a spline runs); at a step: a spline runs
    bool inFight = false;   // the bot is in combat
    bool ghost = false;     // dead or a ghost
    bool aboard = false;    // on a transport or a vehicle
    bool inFlight = false;  // on a flight path
    bool resting = false;   // its recovery runs (AwarenessRules::Recovery: begun, not ended)
    bool sick = false;      // recovering only by its sickness (AS.57)
};

inline bool Watches(WatchIn const& in)
{
    if (in.ghost || in.aboard || in.inFlight)
        return false;
    return in.resting || (!in.inFight && (in.moves || in.sick));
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
// picture holds it (ThreatWalkRules.h asks whether it is in the way)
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

// The walk's choice (AS18a; AS.31, AS.33, AS.49 to AS.53; INTERFACE.md §19.7): what a walking bot does about each
// creature that has its attention: nothing, go round, attack, wait, or raise danger; and, on a way whose end is only
// its order's and runs dry there, have the walk order again (AS.49). The way is the bot's live spline from the bot, cut
// at WAY_YARDS; whether a heading gains ground is the layer's own first step on a scratch copy (AS.50); what moves and
// what can be taken come from the awareness picture (AS.51). Nothing is kept between looks: the walk's wait clock is
// the caller's, one per creature (AS.53), never awareness's WaitClock
constexpr float WAY_YARDS = 90.0f;            // the way kept
constexpr float WAY_AHEAD_YARDS = 25.0f;      // the walk's point ahead
constexpr float WAY_POINT_YARDS = 3.0f;       // the walk's entry: within this of its point
constexpr float WAY_POINT_STEP = 2.0f;        // past a keep-out the walk's point moves on by this
constexpr std::uint32_t WAY_WAIT_MS = 30000;  // the wait for a creature that moves
constexpr std::size_t WAY_POINTS = 64;

struct Way
{
    std::array<Point, WAY_POINTS> points{};  // the bot's place, then the spline's points on
    std::size_t count = 0;
    bool fresh = false;  // its spline has run no longer than FRESH_WAY_MS: the walk ordered it from here
    bool cut = false;    // cut at WAY_YARDS or at WAY_POINTS: its end is no order's
    // AT61b: the spline is a piece of the way on to the walk's own end (OrderEndOf): the core orders a long
    // corner-search way in the pieces one move packet carries (PointMovementGenerator::OrderPrecomputedPath), and a
    // walk may order a carried piece of its way (Steering::NoteWalkEnd); orderEnd: that end
    bool piece = false;
    Point orderEnd;
};

// AT2a3: a way with its heights, the bot's place first: where the bot will stand when a creature's range passes, the
// band's measure (HeightToWay)
struct WayHeights
{
    std::array<Point, WAY_POINTS> points{};
    std::array<float, WAY_POINTS> z{};
    std::size_t count = 0;
};

// A way is fresh while its spline has run (the core's MoveSpline::timePassed) no longer than two watch intervals: an
// order the walk gives right after a step (`again` wakes the AI at once) is read at the next step one interval and the
// update's lateness later. With one interval such a reorder was never fresh, and `again` stopped the bot over and over
// while each reorder carried it closer, into the creature's reach (AS18c part 4, lab10: six `again` in a row)
constexpr std::uint32_t FRESH_WAY_MS = 2 * WATCH_MS;
inline bool SplineFresh(std::uint32_t splineRunMs) { return splineRunMs <= FRESH_WAY_MS; }

// Only a fresh way's end is the walk's own (AS.49): a place, an object, a chest, a node, a trip's waypoint
inline bool EndIsFinal(Way const& way)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkAnyEndFinal)
        return way.count > 0;
#endif
    return way.count > 0 && way.fresh && !way.cut;
}

// The way from the bot along a path's points, cut at `longest` yards (its last piece shortened) or at WAY_POINTS
inline Way WayOf(Point bot, Point const* path, std::size_t count, bool fresh, float longest = WAY_YARDS)
{
    Way way;
    way.fresh = fresh;
    way.points[0] = bot;
    way.count = 1;
    float length = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (way.count == WAY_POINTS)
        {
            way.cut = true;
            break;
        }
        Point const from = way.points[way.count - 1];
        float const piece = Length(Sub(path[i], from));
        if (length + piece >= longest)
        {
            float const share = piece > 0.0f ? (longest - length) / piece : 0.0f;
            way.points[way.count++] = Add(from, Scale(Sub(path[i], from), share));
            way.cut = length + piece > longest || i + 1 < count;
            break;
        }
        length += piece;
        way.points[way.count++] = path[i];
    }
    return way;
}

// AT61b: a spline's end this far or farther from its order's point is a piece's end, not the order's
constexpr float PIECE_END_YARDS = 5.0f;

// AT61b: an order point this near a walk's noted order is that walk's order (Steering::NoteWalkEnd)
constexpr float NOTED_ORDER_YARDS = 0.5f;

// AT61b: a walk that orders a carried piece of its way notes the order's point and its own end (the travel walk: the
// carried end of its order to a waypoint, a link's stored point or a probed point, its own end the waypoint or the
// stand point round the goal; GoTo's approach: the point within its lookahead, its own end the judged way's end).
// Every other mover orders its own end
struct WalkEnd
{
    Point order;
    Point end;
    bool noted = false;
};

// AT61b: the end the bot's point order walks to, and whether its spline is a piece of the way on to it: the noted
// walk's own end where the order is that walk's, else the order's own point (a plain order; the core cuts any order's
// long way into the pieces one move packet carries, PointMovementGenerator). A piece ends PIECE_END_YARDS or more
// short of that end
inline void OrderEndOf(Way& way, Point splineEnd, Point orderPoint, WalkEnd const& noted)
{
    bool walks = noted.noted && Length(Sub(orderPoint, noted.order)) <= NOTED_ORDER_YARDS;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkOrderEndOnly)
        walks = false;
#endif
    way.orderEnd = walks ? noted.end : orderPoint;
    way.piece = Length(Sub(splineEnd, way.orderEnd)) >= PIECE_END_YARDS;
}

// AT61b (AT.27, §3.13 rule 2): the way on to the walk's end: a piece's points, then its order's point, cut at
// `longest` yards as WayOf cuts; any other way as it is. Rule 2 judges the walk's end and prices the way past on it:
// the end of a piece that lies in a creature's keep-out is no walk's end, and the way past lies beyond it
inline Way LegWay(Way const& way, float longest = WAY_YARDS)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPieceFinal)
        return way;
#endif
    if (!way.piece || way.cut || !way.count)
        return way;
    std::array<Point, WAY_POINTS> path{};
    std::size_t count = 0;
    for (std::size_t i = 1; i < way.count; ++i)
        path[count++] = way.points[i];
    if (count == path.size())
        return way;
    path[count++] = way.orderEnd;
    return WayOf(way.points[0], path.data(), count, way.fresh, longest);
}

inline float WayLength(Way const& way)
{
    float length = 0.0f;
    for (std::size_t i = 1; i < way.count; ++i)
        length += Length(Sub(way.points[i], way.points[i - 1]));
    return length;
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
    Unknown  // the picture lacks it or cannot judge it: not takeable, and it counts as one that moves
};

// The walk's wait for one creature (AS.53): its own clock, from its first wait answer, kept by the caller
struct WayWait
{
    bool on = false;
    std::uint32_t sinceMs = 0;
};

// A creature with the bot's attention, as the choice reads it
struct Met
{
    Unit unit;            // its near picture's unit, the same as in the picture handed in
    bool wanted = false;  // its order's target
    Judged judged = Judged::Unknown;
    bool moves =
        false;  // it wanders or patrols (the awareness picture's wanderYards above 0, or motion Wandering or Path)
    WayWait wait;
    // AT60 (§3.13 rule 3): the walk has gone round it and the bot has not left it behind yet: not gone round again.
    // The caller's mark, cleared once the creature is off the rest of the way
    bool wentRound = false;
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

// Only a creature with neither wander nor path stays put (AS.33); an unknown one counts as moving (AS.51), and so does
// a player (WP66)
inline bool Moves(Met const& met)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkWaitsForStayer)
        return true;
#endif
    return met.unit.player || met.judged == Judged::Unknown || met.moves;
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

// Whether a point lies inside a default keep-out of the picture, the order's target's dropped
inline bool InKeepOut(Point at, Unit const* units, std::size_t unitCount, Met const* met, std::size_t metCount,
                      float petYards)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        if (Wanted(units[u].id, met, metCount))
            continue;
        Point centre;
        float radius = 0.0f;
        if (KeepOutOf(units[u], petYards, centre, radius) && Length(Sub(at, centre)) < radius)
            return true;
    }
    return false;
}

// The walk's point (AS18b): the first place WAY_AHEAD_YARDS plus whole WAY_POINT_STEPs on along the way that lies
// outside every default keep-out (the order's targets' dropped), else the way's end. A point inside a keep-out wider
// than WAY_AHEAD_YARDS (a pet's distance added, creatures side by side) held the bot at the keep-out's edge beside the
// creature: the nearest place to the point that keeps out, where no step gains (lab10, the pet case)
inline Point WalkPoint(Way const& way, Unit const* units, std::size_t unitCount, Met const* met, std::size_t metCount,
                       float petYards)
{
    if (!way.count)
        return {};
    float const length = WayLength(way);
    for (float yards = WAY_AHEAD_YARDS; yards < length; yards += WAY_POINT_STEP)
    {
        Point const point = Ahead(way, yards);
        if (!InKeepOut(point, units, unitCount, met, metCount, petYards))
            return point;
    }
    return way.points[way.count - 1];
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

// The rest of a kept way from where the bot stands: the bot's place, the nearest place on the way, and the way on
inline Way Rest(Way const& kept, Point at)
{
    Way rest;
    rest.fresh = kept.fresh;
    rest.cut = kept.cut;
    rest.points[0] = at;
    rest.count = 1;
    if (!kept.count)
        return rest;
    Point nearest = kept.points[0];
    float best = Length(Sub(at, nearest));
    std::size_t next = 1;
    for (std::size_t i = 1; i < kept.count; ++i)
    {
        Point const a = kept.points[i - 1];
        Point const d = Sub(kept.points[i], a);
        float const length2 = Dot(d, d);
        float const t = length2 > 0.0f ? std::clamp(Dot(Sub(at, a), d) / length2, 0.0f, 1.0f) : 0.0f;
        Point const q = Add(a, Scale(d, t));
        float const yards = Length(Sub(at, q));
        if (yards < best)
        {
            best = yards;
            nearest = q;
            next = i;
        }
    }
    auto const add = [&rest](Point p)
    {
        if (Length(Sub(p, rest.points[rest.count - 1])) <= KEPT_YARDS)
            return;
        if (rest.count == WAY_POINTS)
        {
            rest.cut = true;
            return;
        }
        rest.points[rest.count++] = p;
    };
    add(nearest);
    for (std::size_t i = next; i < kept.count; ++i)
        add(kept.points[i]);
    return rest;
}

// The detour has run dry (AS.49): the walk's point sits at the way's end (the way is no longer than WAY_AHEAD_YARDS,
// or no place from there on lies outside every keep-out), and that end lies inside a keep-out or where the bot stands.
// Asked of a kept way's rest, and of a way that is not fresh at the choice. By length alone a stale way of 40 yd whose
// end lay 3 yd from a creature of reach 30 was gone round towards that end: the bot stood at the keep-out's edge until
// the net (AS18c, lab10's guarded chest)
inline bool RunsDry(Way const& rest, Unit const* units, std::size_t unitCount, Met const* met, std::size_t metCount,
                    float petYards)
{
    if (!rest.count)
        return false;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkDryByLength && WayLength(rest) > WAY_AHEAD_YARDS)
        return false;
#endif
    Point const end = rest.points[rest.count - 1];
    if (Length(Sub(WalkPoint(rest, units, unitCount, met, metCount, petYards), end)) > 0.01f)
        return false;
    return Length(Sub(end, rest.points[0])) <= WAY_POINT_YARDS ||
           InKeepOut(end, units, unitCount, met, metCount, petYards);
}

// The bot as the withdraw's attention reads it (AS18b): walking the rest of its kept way at its speed (towards the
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

// The walk source withdraws (AS.32) when no creature with attention, the order's target and one that fights aside,
// is on the rest of its kept way. A player is no creature's detour's (ThreatWalkRules.h)
inline bool Withdraws(Way const& rest, Met const* met, std::size_t metCount, float petYards)
{
    for (std::size_t i = 0; i < metCount; ++i)
        if (!met[i].wanted && !IsThreat(met[i].unit) && !Fights(met[i].unit) && OnWay(met[i].unit, petYards, rest))
            return false;
    return true;
}

// The walk source at each step while it holds (AS18b, AS.49): its entry moves on along the rest of its kept way, or it
// hands the bot back because the way is clear, the rest ran dry, a fight began, its net ran out, or a detour round a
// creature the bot can take spent its own time (AT60) or found its way past closed by another creature (AT.31)
enum class WalkKeep : std::uint8_t
{
    Renew,
    Clear,
    Dry,
    Fight,
    Net,
    Spent,
    Closed
};

constexpr std::uint32_t WALK_NET_MS = 30000;  // a detour's bound: a pocket or a creature that keeps pace ends it

inline char const* WordOf(WalkKeep keep)
{
    constexpr std::array<char const*, 7> WORDS{"renew", "clear", "dry", "fight", "net", "spent", "closed"};
    return WORDS[static_cast<std::size_t>(keep)];
}

// AT60 (§3.13 rules 2 and 3, AT.21): a creature the bot can take is gone round only where a way past is there and
// costs less time than the fight, else attacked; the detour round it has its own time. Tuning values
constexpr float FIGHT_SECONDS = 10.0f;             // the fight's time before the bot has won one (live: AT61's mean)
constexpr float WAY_PAST_SLACK_YARDS = 0.5f;       // the way past keeps this far outside the creature's keep-out
constexpr float WAY_PAST_PIECE_YARDS = 0.1f;       // a piece this short asks no ground
constexpr float WAY_PAST_MARGIN_SECONDS = 1.5f;    // a detour round it may run this much longer than its price
constexpr std::uint32_t WAY_PAST_STILL_MS = 1000;  // ... and stand or make no progress this long

// The detour round a creature the bot can take, as its caller keeps it (AT60, rule 3; AT61: the way past walked as
// priced, PastAim)
struct WalkPast
{
    bool on = false;            // the detour goes round a creature the bot can take
    float seconds = 0.0f;       // what its way past was priced at (PastWay::seconds)
    std::uint32_t stillMs = 0;  // how long the bot has stood blocked or made no progress (the report's states)
    Point from;                 // AT61: where the bot stood when it was priced, the first piece's start
    Point side;                 // AT61: where its two pieces meet beside the creature (PastWay::side)
    Point to;                   // AT61, AT.27: the point beyond the creature it was priced to (PastWay::to)
    std::uint8_t piece = 0;     // AT61: the piece the bot walks (0, 1); 2: both walked
    std::uint64_t id = 0;       // AT61b: the creature it goes round
    bool again = false;         // AT.31: its way past was planned again once already; closed again, it is spent
};

// The way past a creature the bot can take (WayPast): where its two straight pieces meet beside the creature, where the
// second ends on the way beyond the creature (AT.27, PastPoint), its walk at the bot's speed (the detour's price) and
// its cost against the fight: its length less the straight line's to that point, over the bot's speed
struct PastWay
{
    bool found = false;
    Point side;
    Point to;
    float seconds = 0.0f;
    float extraSeconds = 0.0f;
    std::uint8_t groundTests = 0;
    std::uint8_t shortPiece = 0;  // AT61b: none found: the first ground question that fell short (1, 2), 0 none
    float shortReached = 0.0f;    // ... and the yards it reached
};

// AT61b: why a creature the bot can take has no way past (the walk row's `nopast`): no point of the way beyond it
// (PastPoint), no side whose pieces keep out of every default keep-out, the ground of its first or second piece; or
// it was not priced: the way's own end lies in its keep-out, or it was gone round already
enum class NoPast : std::uint8_t
{
    None,
    Beyond,
    Pieces,
    GroundFirst,
    GroundSecond,
    Destination,
    Again
};

// AT61 (§3.13 rules 2 and 3): the detour walks its way past as it was priced: the side point, then the point ahead it
// was priced to, both fixed. A piece is walked once the bot is within the walk entry's yards of its end
// (WAY_POINT_YARDS: the layer counts it there) or past its end along it; after both the aim is the walk's point ahead
// as it moves on (`ahead`), for what is left of the detour. A detour that is no way past aims at `ahead`. A point that
// moves on with the bot gives no progress the layer can measure (its NoProgress after NO_PROGRESS_MS). `within`: how
// near a piece's end counts as walked
inline Point PastAim(WalkPast& past, Point bot, Point ahead, float within = WAY_POINT_YARDS)
{
    if (!past.on)
        return ahead;
    std::array<Point, 2> const starts{past.from, past.side};
    std::array<Point, 2> const ends{past.side, past.to};
    while (past.piece < 2)
    {
        Point const end = ends[past.piece];
        Point const toBot = Sub(bot, end);
        bool walked = Length(toBot) <= within || Dot(toBot, Sub(end, starts[past.piece])) >= 0.0f;
#ifdef STEERING_RULES_MUTANTS
        walked = walked || mutant == Mutant::WalkPastAimsAhead;
#endif
        if (!walked)
            break;
        ++past.piece;
    }
    return past.piece < 2 ? ends[past.piece] : ahead;
}

// Whether a straight piece stays outside every default keep-out of the picture (the order's targets' dropped, and
// `except`'s), a free creature's disc swept over ATTENTION_SECONDS straight on, as on the way (OnWay)
inline bool PieceClear(Point a, Point b, Unit const* units, std::size_t unitCount, Met const* met, std::size_t metCount,
                       float petYards, std::uint64_t except = 0)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        if ((except && units[u].id == except) || Wanted(units[u].id, met, metCount))
            continue;
        Point centre;
        float radius = 0.0f;
        if (!KeepOutOf(units[u], petYards, centre, radius))
            continue;
        if (PieceToPiece(a, b, centre, Add(centre, Scale(Velocity(units[u]), ATTENTION_SECONDS))) < radius)
            return false;
    }
    return true;
}

// AT.31 (§3.13 rules 2 and 3): the way past a detour walks is closed: what is left of it, from the bot (the rest's
// first point) to the side point and on to the point it was priced to, crosses the default keep-out of a creature
// other than the one it goes round. A way past reaches farther than the bot sees (AT.27), so a creature seen on the
// way may stand there; its own creature's reach is the detour's time and still clock's. After both pieces: never
inline bool PastClosed(Way const& rest, Unit const* units, std::size_t unitCount, Met const* met, std::size_t metCount,
                       WalkPast const& past, float petYards)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPastNoReplan)
        return false;
#endif
    if (!past.on || past.piece >= 2 || !rest.count)
        return false;
    Point const bot = rest.points[0];
    if (!PieceClear(bot, past.piece == 0 ? past.side : past.to, units, unitCount, met, metCount, petYards, past.id))
        return true;
    return past.piece == 0 && !PieceClear(past.side, past.to, units, unitCount, met, metCount, petYards, past.id);
}

// AT61b (§3.13 rule 3, AT.27): the creature a detour goes round still lies on the rest of the way, with the bot's
// attention or without it. Attention lapses beside a creature farther off than ATTENTION_YARDS (the bot's heading turns
// off it), and a way clear by attention alone handed the bot back short of its way past: the walk's next look found
// the creature ahead again, gone round already, and attacked it (lab10, open-cheap)
inline bool PastAhead(Way const& rest, Unit const* units, std::size_t unitCount, WalkPast const& past, float petYards)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPastClearsAhead)
        return false;
#endif
    if (!past.on)
        return false;
    for (std::size_t u = 0; u < unitCount; ++u)
        if (units[u].id == past.id)
            return !Busy(units[u]) && !Fights(units[u]) && OnWay(units[u], petYards, rest);
    return false;
}

inline WalkKeep KeepWalk(Way const& rest, Unit const* units, std::size_t unitCount, Met const* met,
                         std::size_t metCount, float petYards, bool inFight, std::uint32_t steeredMs,
                         WalkPast const& past = {})
{
    if (inFight)
        return WalkKeep::Fight;
    if (Withdraws(rest, met, metCount, petYards) && !PastAhead(rest, units, unitCount, past, petYards))
        return WalkKeep::Clear;
    if (past.on)
    {
        // AT.31: a closed way past is planned again from where the bot stands (the walk's next look); once only, so
        // closed again it is spent and the creature attacked: every detour ends
        if (PastClosed(rest, units, unitCount, met, metCount, past, petYards))
        {
#ifdef STEERING_RULES_MUTANTS
            if (mutant == Mutant::WalkPastReplansAgain)
                return WalkKeep::Closed;
#endif
            return past.again ? WalkKeep::Spent : WalkKeep::Closed;
        }
        bool over = static_cast<float>(steeredMs) >= (past.seconds + WAY_PAST_MARGIN_SECONDS) * 1000.0f;
        bool still = past.stillMs >= WAY_PAST_STILL_MS;
#ifdef STEERING_RULES_MUTANTS
        over = over && mutant != Mutant::WalkPastNoSpent;
        still = still && mutant != Mutant::WalkPastNoStill;
#endif
        if (over || still)
            return WalkKeep::Spent;
    }
    if (RunsDry(rest, units, unitCount, met, metCount, petYards))
        return WalkKeep::Dry;
    return steeredMs >= WALK_NET_MS ? WalkKeep::Net : WalkKeep::Renew;
}

enum class WalkAnswer : std::uint8_t
{
    Nothing,
    Round,   // the layer becomes active with the walk's entry (AS.32)
    Attack,  // the order's target (the executor's pick), or a takeable creature with no way round
    Wait,    // under the keep-outs, on the walk's own clock
    Danger,  // "way blocked" (AS.33)
    Again    // the way that is not fresh ran dry: the walk orders again from where the bot stands (AS.49)
};

enum class WalkWhy : std::uint8_t
{
    OffWay,
    Fights,
    Wanted,
    Round,
    Takes,
    Moves,
    WaitedOut,
    StaysPut,
    RunDry,
    Cheaper,  // AT60: a creature the bot can take whose way past costs less time than the fight
    Threat    // WP67a: a player the bot keeps away from
};

inline char const* WordOf(WalkAnswer answer)
{
    constexpr std::array<char const*, 6> WORDS{"nothing", "round", "attack", "wait", "danger", "again"};
    return WORDS[static_cast<std::size_t>(answer)];
}

inline char const* WordOf(WalkWhy why)
{
    constexpr std::array<char const*, 11> WORDS{"off_way",    "fights",    "wanted",  "round",   "takes", "moves",
                                                "waited_out", "stays_put", "run_dry", "cheaper", "threat"};
    return WORDS[static_cast<std::size_t>(why)];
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

// AT62 (§3.13 rule 4): the attack begins. One path from the walk's answer "attack" to the fight, whoever picked the
// creature: the order's held target of a kill is the quest executor's own engagement, run at once; every other
// creature goes through the attack door; the held target of other work (talk, use, an object, an event's giver) is
// never attacked. The fight opens within OPEN_YARDS and in sight. A creature out of either stays chosen: the caller
// counts it wanted (its keep-out dropped, Choose's Wanted answer) and the bot keeps to its way, which leads there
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

struct WalkChoice
{
    std::uint64_t id = 0;
    WalkAnswer answer = WalkAnswer::Nothing;
    WalkWhy why = WalkWhy::OffWay;
    bool onWay = false;
    bool destination = false;      // the way's end is the walk's own and lies inside its keep-out
    PastWay past;                  // AT60: the way past a creature the bot can take, when it was priced
    NoPast noPast = NoPast::None;  // AT61b: why it has no way past
};

struct WalkIn
{
    Bot bot;  // its place is the way's first point
    Way way;
    Unit const* units = nullptr;  // the near picture: the probe's keep-outs
    std::size_t unitCount = 0;
    Met const* met = nullptr;  // the creatures with attention
    std::size_t metCount = 0;
    std::uint8_t defaultRank = 0;  // Steering::Rank::DefaultKeepOut
    std::uint8_t walkRank = 0;     // Steering::Rank::Walk
    std::uint8_t walkSource = 0;   // Steering::Source::Walk
    std::uint32_t nowMs = 0;
    float fightSeconds = FIGHT_SECONDS;  // AT60: the bot's own fight against one enemy (AT61 fills it)
};

struct WalkOut
{
    std::array<WalkChoice, UNITS_MAX> each{};  // per creature with attention, in the order handed in
    std::size_t count = 0;
    WalkAnswer answer = WalkAnswer::Nothing;  // the bot's one answer
    std::uint64_t lead = 0;                   // the creature that gives it; 0 for nothing
    Point point;                              // the walk's point ahead
    bool probed = false;
    bool gains = false;  // a heading gains ground
    Decision probe;      // the probe's decision, when it ran
};

// "A heading gains ground" (AS.50): the layer's step on a scratch copy, the picture's default keep-outs and the walk's
// entries, with the same ground; a move on which every keep-out holds over the horizon and the walk's entry closes
template <typename PieceGround>
bool Probe(WalkIn const& in, Point point, Decision& decision, PieceGround&& pieceGround)
{
    auto const ground = [&pieceGround](float angle, float yards)
    { return pieceGround(static_cast<GroundAnswer const*>(nullptr), angle, yards); };
    std::array<Entry, LIST_MAX> entries{};
    std::size_t const count =
        WalkEntries(point, in.met, in.met ? in.metCount : 0, in.walkRank, entries.data(), entries.size());
    for (std::size_t e = 0; e < count; ++e)
        entries[e].source = in.walkSource;
    Input probe;
    probe.bot = in.bot;
    probe.units = in.units;
    probe.unitCount = in.units ? in.unitCount : 0;
    probe.entries = entries.data();
    probe.entryCount = count;
    probe.defaultRank = in.defaultRank;
    probe.nowMs = in.nowMs;
#ifdef STEERING_RULES_MUTANTS
    auto const open = [&in](float angle, float yards)
    {
        return GroundAnswer{Ground::Floor, yards, in.bot.x + std::cos(angle) * yards,
                            in.bot.y + std::sin(angle) * yards, 0.0f};
    };
    Output const out = mutant == Mutant::WalkRoundBlind ? Decide(probe, open) : Decide(probe, ground);
#else
    Output const out = Decide(probe, ground);
#endif
    decision = out.decision;
    if (out.decision.move != Move::Go)
        return false;
    for (std::size_t e = out.prepared.listCount; e < out.prepared.entryCount; ++e)
        if (out.report.entries[e].state != EntryState::Holds)
            return false;
    EntryReport const& walk = out.report.entries[0];
    return walk.state == EntryState::Broken && walk.closing;
}

// AT.27 (§3.13 rule 2): the points of the way beyond the creature where a way past may end: the places on along the
// way, from the walk's point ahead (WAY_AHEAD_YARDS) or from where the way comes nearest the creature when that lies
// farther, in whole WAY_POINT_STEPs and then the way's end, that lie outside the creature's keep-out swept over the
// horizon (as PieceClear sweeps it) and outside every other default keep-out (the order's targets' dropped). For a
// creature within the walk's point the first is the walk's point. None where the way ends first (cut at WAY_YARDS, or
// its end inside a keep-out): no way past, the creature is attacked. WayPast takes the cheapest of them (AT61b)
constexpr std::size_t PAST_POINTS = static_cast<std::size_t>(WAY_YARDS / WAY_POINT_STEP) + 2;
struct PastEnds
{
    std::array<Point, PAST_POINTS> points{};
    std::size_t count = 0;
};

inline bool PastPoints(Way const& way, Unit const& creature, Unit const* units, std::size_t unitCount, Met const* met,
                       std::size_t metCount, float petYards, PastEnds& out)
{
    out.count = 0;
    Point centre;
    float radius = 0.0f;
    if (way.count < 2 || !KeepOutOf(creature, petYards, centre, radius))
        return false;
    Point const later = Add(centre, Scale(Velocity(creature), ATTENTION_SECONDS));
    float nearest = std::numeric_limits<float>::max();
    float nearestAlong = 0.0f;
    float length = 0.0f;
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const a = way.points[i - 1];
        Point const d = Sub(way.points[i], a);
        float const piece = Length(d);
        float const t = piece > 0.0f ? std::clamp(Dot(Sub(centre, a), d) / (piece * piece), 0.0f, 1.0f) : 0.0f;
        float const off = Length(Sub(centre, Add(a, Scale(d, t))));
        if (off < nearest)
        {
            nearest = off;
            nearestAlong = length + t * piece;
        }
        length += piece;
    }
    auto const beyond = [&](Point at)
    {
        return SegmentMin(Sub(centre, at), Sub(later, at)) >= radius &&
               !InKeepOut(at, units, unitCount, met, metCount, petYards);
    };
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPastToAhead)
    {
        out.points[0] = WalkPoint(way, units, unitCount, met, metCount, petYards);
        out.count = 1;
        return true;
    }
#endif
    float const from = std::max(WAY_AHEAD_YARDS, nearestAlong);
    for (float yards = from; yards < length && out.count + 1 < out.points.size(); yards += WAY_POINT_STEP)
    {
        Point const at = Ahead(way, yards);
        if (beyond(at))
            out.points[out.count++] = at;
    }
    Point const end = way.points[way.count - 1];
    if (from <= length && beyond(end))
        out.points[out.count++] = end;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPastFirstPoint)
        out.count = std::min<std::size_t>(out.count, 1);
#endif
    return out.count > 0;
}

inline Point Turned(Point a, float angle)
{
    float const c = std::cos(angle);
    float const s = std::sin(angle);
    return {a.x * c - a.y * s, a.x * s + a.y * c};
}

// AT60 (§3.13 rule 2): the way past a creature the bot can take. Two candidates, the creature on the bot's right or on
// its left, each two straight pieces: from the bot to a point beside the creature, where the bot's tangent to its
// keep-out widened by WAY_PAST_SLACK_YARDS meets the point's tangent, and on to a point of the way beyond the creature
// (PastPoints); where the straight line to the point already passes the widened keep-out on that side, that line,
// split nearest the creature. Each side ends at the point that makes it cheapest (AT61b: a point just outside the
// keep-out bends the two tangents nearly parallel and their corner runs far off; lab10's open-cheap lane 1 priced
// 19.8 s where a point farther on cost 3). Both pieces lie outside every default keep-out (PieceClear) and pass the
// ground, the second asked from the first's end (floors lie over each other). The cheaper valid side, its ground asked
// first: at most four ground questions. None while the bot lies in the creature's keep-out, or the bot cannot move.
// `ground(after, angle, yards)`: the floor walked straight from the bot's place (after null) or from an answer's end.
// `slack`: how much the keep-out is widened by
template <typename PieceGround>
PastWay WayPast(Bot const& bot, PastEnds const& ends, Unit const& creature, Unit const* units, std::size_t unitCount,
                Met const* met, std::size_t metCount, PieceGround&& ground, float slack = WAY_PAST_SLACK_YARDS)
{
    PastWay none;
    Point centre;
    float radius = 0.0f;
    if (bot.speed <= 0.0f || !KeepOutOf(creature, bot.petYards, centre, radius))
        return none;
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::WalkPastThroughKeepOuts)
    {
        units = &creature;
        unitCount = 1;
    }
#endif
    Point const from{bot.x, bot.y};
    Point const toCentre = Sub(centre, from);
    float const fromBot = Length(toCentre);
    if (fromBot <= radius)
        return none;
    float const wide = radius + slack;
    std::array<PastWay, 2> sides{};
    for (std::size_t s = 0; s < 2; ++s)
    {
        float const turn = s == 0 ? 1.0f : -1.0f;  // 1: the creature on the bot's right, the bot turned left of it
        PastWay& side = sides[s];
        for (std::size_t e = 0; e < ends.count && e < ends.points.size(); ++e)
        {
            Point const point = ends.points[e];
            Point const back = Sub(centre, point);
            float const fromPoint = Length(back);
            if (fromPoint <= radius)
                continue;
            Point const line = Sub(point, from);
            float const direct = Length(line);
            float const lineSide = CrossOf(line, toCentre);  // below 0: the creature lies on the straight line's right
            bool const straight = (s == 0 ? lineSide <= 0.0f : lineSide > 0.0f) &&
                                  SegmentMin(Sub(from, centre), Sub(point, centre)) >= wide;
            Point corner;
            if (straight)
            {
                float const length2 = Dot(line, line);
                float const t = length2 > 0.0f ? std::clamp(Dot(toCentre, line) / length2, 0.0f, 1.0f) : 0.0f;
                corner = Add(from, Scale(line, t));
            }
            else
            {
                Point const u =
                    Turned(Scale(toCentre, 1.0f / fromBot), turn * std::asin(std::min(1.0f, wide / fromBot)));
                Point const v =
                    Turned(Scale(back, 1.0f / fromPoint), -turn * std::asin(std::min(1.0f, wide / fromPoint)));
                float const den = CrossOf(u, v);
                if (std::fabs(den) < 1e-4f)
                    continue;
                float const t = CrossOf(line, v) / den;
                float const k = CrossOf(line, u) / den;
                if (t < 0.0f || k < 0.0f)
                    continue;
                corner = Add(from, Scale(u, t));
            }
            float const first = Length(Sub(corner, from));
            float const second = Length(Sub(point, corner));
            float const extra = std::max(0.0f, first + second - direct) / bot.speed;
            if ((side.found && extra >= side.extraSeconds) ||
                !PieceClear(from, corner, units, unitCount, met, metCount, bot.petYards) ||
                !PieceClear(corner, point, units, unitCount, met, metCount, bot.petYards))
                continue;
            side.found = true;
            side.side = corner;
            side.to = point;
            side.seconds = (first + second) / bot.speed;
            side.extraSeconds = extra;
        }
    }
    std::size_t const cheaper =
        sides[1].found && (!sides[0].found || sides[1].extraSeconds < sides[0].extraSeconds) ? 1 : 0;
    std::uint8_t questions = 0;
    for (std::size_t n = 0; n < 2; ++n)
    {
        PastWay& side = sides[n == 0 ? cheaper : 1 - cheaper];
        if (!side.found)
            continue;
        Point const one = Sub(side.side, from);
        Point const two = Sub(side.to, side.side);
        float const first = Length(one);
        float const second = Length(two);
        bool passes = true;
#ifdef STEERING_RULES_MUTANTS
        bool const blind = mutant == Mutant::WalkPastNoGround;
        bool const fromBotOnly = mutant == Mutant::WalkPastFromBot;
#else
        bool constexpr blind = false;
        bool constexpr fromBotOnly = false;
#endif
        GroundAnswer start;
        bool started = false;
        if (!blind && first >= WAY_PAST_PIECE_YARDS)
        {
            ++questions;
            start = ground(static_cast<GroundAnswer const*>(nullptr), std::atan2(one.y, one.x), first);
            started = true;
            passes = Passes(start, first);
            if (!passes && !none.shortPiece)
            {
                none.shortPiece = 1;
                none.shortReached = start.reached;
            }
        }
        if (passes && !blind && second >= WAY_PAST_PIECE_YARDS)
        {
            ++questions;
            GroundAnswer const* after = started && !fromBotOnly ? &start : nullptr;
            GroundAnswer const answer = ground(after, std::atan2(two.y, two.x), second);
            passes = Passes(answer, second);
            if (!passes && !none.shortPiece)
            {
                none.shortPiece = 2;
                none.shortReached = answer.reached;
            }
        }
        if (!passes)
            continue;
        side.groundTests = questions;
        side.shortPiece = none.shortPiece;  // AT61b: the cheaper side's ground fell short (the walk row's `short`)
        side.shortReached = none.shortReached;
        return side;
    }
    none.groundTests = questions;
    return none;
}

// The bot's one answer among its creatures': an attack, then danger, a wait, ordering again, going round; among equals
// the nearest creature
inline void Settle(WalkIn const& in, WalkOut& out)
{
    constexpr std::array<std::uint8_t, 6> PRIORITY{0, 1, 5, 3, 4, 2};  // by WalkAnswer
    out.answer = WalkAnswer::Nothing;
    out.lead = 0;
    std::uint8_t best = 0;
    float bestYards = 0.0f;
    for (std::size_t i = 0; i < out.count; ++i)
    {
        WalkChoice const& choice = out.each[i];
        std::uint8_t const priority = PRIORITY[static_cast<std::size_t>(choice.answer)];
        if (!priority)
            continue;
        float const yards = Length(Sub(Point{in.met[i].unit.x, in.met[i].unit.y}, Point{in.bot.x, in.bot.y}));
        if (priority > best ||
            (priority == best && (yards < bestYards || (yards == bestYards && choice.id < out.lead))))
        {
            best = priority;
            bestYards = yards;
            out.answer = choice.answer;
            out.lead = choice.id;
        }
    }
}

// The choice (AS.31's table; AS.33; AS.49 to AS.51; AT60), per creature with attention: the order's target is
// attacked when takeable, else left to its executor; one that fights the bot is the fight's; one off the way gets
// nothing. On the way, one the bot can take (AT.21): gone round where a way past to a point of the way beyond it
// (PastPoints, AT.27) is there and costs less time than the fight (WayPast), and it was not gone round already; else
// attacked. Its way's end and its way past are the way's on to the walk's end (LegWay, AT61b): a piece's end is none.
// One it cannot take: on a way that is not fresh and runs dry, the walk orders again; else where a heading gains
// ground and the way's own end does not lie in its keep-out, it is gone round; else one that moves is waited for until
// its net, and one that stays put raises danger. The probe runs at most once, only for a creature on the way the bot
// cannot take. The bot's one answer: Settle.
// `ground(after, angle, yards)`: as WayPast's; the probe asks it from the bot's place
template <typename PieceGround>
WalkOut Choose(WalkIn const& in, PieceGround&& ground)
{
    WalkOut out;
    out.count = in.met ? std::min(in.metCount, UNITS_MAX) : 0;
    float const pet = in.bot.petYards;
    std::size_t const unitCount = in.units ? in.unitCount : 0;
    out.point = WalkPoint(in.way, in.units, unitCount, in.met, out.count, pet);
    bool const ownEnd = EndIsFinal(in.way);
    // AT61b: a creature the bot can take is judged on the way on to the walk's end (LegWay)
    Way const leg = LegWay(in.way);
    bool const legEnd = EndIsFinal(leg);
    bool ask = false;
    std::array<bool, UNITS_MAX> decided{};
    for (std::size_t i = 0; i < out.count; ++i)
    {
        Met const& met = in.met[i];
        WalkChoice& choice = out.each[i];
        choice.id = met.unit.id;
        // WP67a: a player is ThreatWalkRules.h's (AnswerThreats)
        if (IsThreat(met.unit))
            continue;
        if (Wanted(met.unit.id, in.met, out.count))
        {
            choice.why = WalkWhy::Wanted;
            choice.answer = Takeable(met) ? WalkAnswer::Attack : WalkAnswer::Nothing;
            continue;
        }
        if (Fights(met.unit))
        {
            choice.why = WalkWhy::Fights;
            continue;
        }
        choice.onWay = OnWay(met.unit, pet, in.way);
        if (!choice.onWay)
            continue;
#ifdef STEERING_RULES_MUTANTS
        bool const takes = Takeable(met) && mutant != Mutant::WalkTakeableProbe;
        bool const priced = takes || mutant == Mutant::WalkPastForAll;
        bool const again = met.wentRound && mutant != Mutant::WalkRoundsAgain;
        bool const anyCost = mutant == Mutant::WalkPastAnyCost;
#else
        bool const takes = Takeable(met);
        bool const priced = takes;
        bool const again = met.wentRound;
        bool constexpr anyCost = false;
#endif
        Way const& judged = priced ? leg : in.way;
        Point centre;
        float radius = 0.0f;
        choice.destination = (priced ? legEnd : ownEnd) && KeepOutOf(met.unit, pet, centre, radius) &&
                             Length(Sub(judged.points[judged.count - 1], centre)) < radius;
        if (priced)
            choice.noPast = choice.destination ? NoPast::Destination : again ? NoPast::Again : NoPast::None;
        if (priced && !choice.destination && !again)
        {
            PastEnds beyond;
            if (PastPoints(judged, met.unit, in.units, unitCount, in.met, out.count, pet, beyond))
            {
                choice.past = WayPast(in.bot, beyond, met.unit, in.units, unitCount, in.met, out.count, ground);
                choice.noPast = choice.past.found             ? NoPast::None
                                : choice.past.shortPiece == 1 ? NoPast::GroundFirst
                                : choice.past.shortPiece == 2 ? NoPast::GroundSecond
                                                              : NoPast::Pieces;
            }
            else
                choice.noPast = NoPast::Beyond;
            if (choice.past.found && (anyCost || choice.past.extraSeconds < in.fightSeconds))
            {
                choice.answer = WalkAnswer::Round;
                choice.why = WalkWhy::Cheaper;
                decided[i] = true;
                continue;
            }
        }
#ifdef STEERING_RULES_MUTANTS
        if (takes && mutant == Mutant::WalkTakeableWaits && Moves(met))
        {
            choice.answer = WalkAnswer::Wait;
            choice.why = WalkWhy::Moves;
            decided[i] = true;
            continue;
        }
#endif
        if (takes)
        {
            choice.answer = WalkAnswer::Attack;
            choice.why = WalkWhy::Takes;
            decided[i] = true;
            continue;
        }
        ask = ask || !choice.destination;
    }
    bool const dry = ask && !ownEnd && RunsDry(in.way, in.units, unitCount, in.met, out.count, pet);
    if (ask && !dry)
    {
        out.probed = true;
        out.gains = Probe(in, out.point, out.probe, ground);
    }
    for (std::size_t i = 0; i < out.count; ++i)
    {
        Met const& met = in.met[i];
        WalkChoice& choice = out.each[i];
        if (!choice.onWay || decided[i])
            continue;
#ifdef STEERING_RULES_MUTANTS
        if (mutant == Mutant::WalkFightsOnWay)
        {
            choice.answer = WalkAnswer::Attack;
            choice.why = WalkWhy::Takes;
            continue;
        }
#endif
        if (!choice.destination && dry)
        {
            choice.answer = WalkAnswer::Again;
            choice.why = WalkWhy::RunDry;
        }
        else if (!choice.destination && out.gains)
        {
            choice.answer = WalkAnswer::Round;
            choice.why = WalkWhy::Round;
        }
        else if (Takeable(met))
        {
            choice.answer = WalkAnswer::Attack;
            choice.why = WalkWhy::Takes;
        }
        else if (!Moves(met))
        {
            choice.answer = WalkAnswer::Danger;
            choice.why = WalkWhy::StaysPut;
        }
        else
        {
            bool ranOut = met.wait.on && Ended(met.wait.sinceMs + WAY_WAIT_MS, in.nowMs);
#ifdef STEERING_RULES_MUTANTS
            ranOut = ranOut && mutant != Mutant::WalkNoNet;
#endif
            choice.answer = ranOut ? WalkAnswer::Danger : WalkAnswer::Wait;
            choice.why = ranOut ? WalkWhy::WaitedOut : WalkWhy::Moves;
        }
    }
    Settle(in, out);
    return out;
}

// The walk's wait clock for one creature after a look's answer (AS.53): it starts at the first wait, holds through the
// danger its net raised, and clears at any other answer
inline WayWait NextWait(WayWait const& before, WalkAnswer answer, std::uint32_t nowMs)
{
    if (answer == WalkAnswer::Wait)
        return before.on ? before : WayWait{true, nowMs};
    if (answer == WalkAnswer::Danger)
        return before;
    return WayWait{};
}

// AS18c (AS.33, AS.53): the walk source's holds, the bot kept at its spot under the keep-outs: a wait for a creature
// that moves, its choice asked again at the quest executor's look pace, and the hold after a danger until the walk
// takes it (Steering::TakeBlocked). Every hold ends: at a fight, or at its bound (the wait's own net raises danger
// first). Tuning values
enum class WalkHold : std::uint8_t
{
    None,
    Wait,
    Blocked
};

enum class HoldKeep : std::uint8_t
{
    Renew,
    Look,  // a wait asks the choice again
    Fight,
    Net
};

constexpr std::uint32_t WALK_LOOK_MS = 2000;     // the quest executor's look (QUEST_SCAN_MS)
constexpr std::uint32_t BLOCKED_HOLD_MS = 3000;  // a walk takes the danger at its next tick
constexpr std::uint32_t WAIT_HOLD_MS = WAY_WAIT_MS + 2 * WALK_LOOK_MS;

inline char const* WordOf(HoldKeep keep)
{
    constexpr std::array<char const*, 4> WORDS{"renew", "look", "fight", "net"};
    return WORDS[static_cast<std::size_t>(keep)];
}

inline HoldKeep KeepHold(WalkHold hold, bool inFight, std::uint32_t heldMs, std::uint32_t sinceLookMs)
{
    if (inFight)
        return HoldKeep::Fight;
    if (heldMs >= (hold == WalkHold::Wait ? WAIT_HOLD_MS : BLOCKED_HOLD_MS))
        return HoldKeep::Net;
    if (hold == WalkHold::Wait && sinceLookMs >= WALK_LOOK_MS)
        return HoldKeep::Look;
    return HoldKeep::Renew;
}
}  // namespace SteeringRules

#endif
