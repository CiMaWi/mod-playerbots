/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FREEFEETRULES_H
#define _PLAYERBOT_FREEFEETRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "FightCircleRules.h"
#include "FightCoverRules.h"
#include "SteeringRules.h"

// The walk on free feet (pvp-2 3.2, VZ3): an attacked bot with no cast to stand for walks, one place a few yards ahead
// after the other. Here: which place (Choose), and whether the one it walks to still serves (Serves). The caller offers
// the places (Fan, RoundEdge) with what only the map knows; what lies at a distance is measured here. When the walk
// begins and what it yields to is FightStandRules' (stance Feet). Game-free, std only, no allocation but the ring's.
// Proven by tests/free-feet-selftest.cpp.
//
// Invariants:
// (a) no place out of the patient's or the target's reach or sight;
// (b) a place is kept until the bot is there or it no longer serves, and the bot turns back only if nothing else
// serves; (c) a cast that waits ends the walk at once (FightStandRules); (d) no walk off the floor, into shut ground or
// into the reach of a melee enemy the bot is not in reach of already; (e) of equal places always the same one.
namespace FreeFeetRules
{
using SteeringRules::Point;

// All [E]
constexpr float AHEAD_YARDS = 6.0f;
constexpr std::size_t FAN = 12;                  // bearings, fixed in the world
constexpr std::size_t WAYS_MAX = FAN + 1;        // ... and the next point round an edge
constexpr float EDGE_NEAR_YARDS = 8.0f;          // the edge may lie this far from the bot
constexpr float EDGE_AHEAD_YARDS = 3.0f;         // longer pieces would cut through the obstacle
constexpr float LEG_LEAST_YARDS = 2.0f;          // a nearer place is no walk
constexpr float REACHED_YARDS = 1.0f;            // the next one is chosen while the bot still runs
constexpr float REACH_SPARE_YARDS = 2.0f;        // a place is chosen this far within a reach, held to the whole of it
constexpr float BLADE_SPARE_YARDS = 1.0f;        // ... and this far outside a melee enemy's
constexpr float PASS_YARDS = 1.0f;               // past an enemy that reaches the bot already, so much nearer at most
constexpr float AWAY_MOST_YARDS = 15.0f;         // farther from a melee attacker than this gains nothing more
constexpr float LINE_COST_YARDS = 3.0f;          // for each shooting attacker that sees the place
constexpr float EDGE_GAIN_YARDS = 2.0f;          // round an edge the attacker's way is longer than it looks
constexpr float TURN_COST_YARDS = 4.0f;          // for a turn right round, less for less
constexpr float BACK_COSINE = -0.5f;             // a turn by more than 120 degrees is one back
constexpr float EQUAL_YARDS = 0.05f;             // places whose worth differs by less are equal ...
constexpr float EQUAL_TURN = 0.01f;              // ... and so are turns
constexpr float FAILED_YARDS = 2.0f;             // a place the bot did not get to is out, and what lies this near to it
constexpr std::uint32_t FAILED_MS = 4000;        // ... for so long
constexpr std::uint32_t KNOWN_MS = 2000;         // the direction of a walk over for longer counts no more
constexpr std::uint32_t CALM_MS = 600;           // attacked by nobody for so long: the walk is over
constexpr std::uint32_t LATE_MS = 1000;          // a walk takes twice its time and this at most
constexpr std::uint32_t ATTACK_GAP_MS = 3000;    // an attack after so long a calm is another one
constexpr std::uint32_t ATTACK_LONG_MS = 10000;  // ... and one that goes on is thought over anew so often
constexpr std::uint32_t SETTLE_MS = 250;         // no walk begins so soon after a cast: the next one may follow at once
constexpr float SLOW_TIMES = 2.0f;  // the lowest Foresight begins a walk so much later than the bot notices
constexpr float DYING_PCT = 35.0f;  // a patient under it waits for no walk
static_assert(LEG_LEAST_YARDS > REACHED_YARDS && EDGE_AHEAD_YARDS > LEG_LEAST_YARDS, "else a place is reached at once");

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    LeavesReach,      // a: a place may lie out of reach
    LeavesSight,      // a: ... or out of sight
    KeepsLost,        // a, d: the place walked to is not looked at again
    ChoosesAnew,      // b: a place is chosen in every step
    TurnsBack,        // b: a turn back counts as any other
    WalksThroughBar,  // c: a cast that waits does not end the walk
    BarAfterPlace,    // c: ... or only at the next place
    WalksOffFloor,    // d
    WalksIntoShut,    // d
    WalksIntoBlade,   // d: a second melee enemy's reach does not count
    TakesNoise,       // e: the last bit of a distance decides
    StandsStill,      // it walks only while a melee enemy reaches it
    WalksCalm,        // it walks on though nobody attacks it
    WalksForever,     // a place it does not get to is never given up
    LeavesPatient,    // it walks though its patient needs the cast
    WalksOverOwner,   // ... and beside another owner of its feet
    TakesUnlooked,    // a, d: a place nobody has looked at counts
    DrawsAnew,        // every blow is a new attack
    WalksAtOnce       // the walk waits for nothing
};

#ifdef FREE_FEET_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// A place a few yards ahead, and what the map says of the straight way to it
struct Way
{
    Point to{};
    bool floor = false;         // the ground carries all of it
    bool shut = false;          // it leads through shut ground
    bool patientSees = false;   // from the place the bot sees its patient ...
    bool targetSees = false;    // ... and its target
    std::uint8_t shooters = 0;  // the shooting attackers that see the place
    bool edge = false;          // it leads round an edge of cover
};

// Whom the bot has to keep in reach and sight; not known: nobody
struct Anchor
{
    bool known = false;
    Point at{};
    float reach = 0.0f;
};

// An enemy player the bot perceives
struct Enemy
{
    Point at{};
    float reach = 0.0f;  // of a melee one's strike
    bool melee = false;
    bool attacks = false;  // the bot
};

struct Facts
{
    Anchor patient;
    Anchor target;
    std::span<Enemy const> enemies;
    std::span<Way const> ways;  // the places ahead, in an order that stays; only when FightStandRules::AsksWays
    Way held;                   // the place walked to, as last looked at: `floor` to `targetSees`
    bool needsBar = false;      // a patient is about to die and only a cast with a cast time saves it
};

// What one walk leaves to the next place, and to the next walk soon after it
struct State
{
    Point direction{};              // of the last way, of length 1
    std::uint32_t directionMs = 0;  // the bot last walked on it; 0: never
    std::uint32_t attackedMs = 0;   // it was last attacked; 0: never
    Point failed{};                 // the place it did not get to
    std::uint32_t failedMs = 0;     // 0: none
};

inline float Yards(Point a, Point b) { return SteeringRules::Length(SteeringRules::Sub(a, b)); }

// The places in the open, all at AHEAD_YARDS
inline std::array<Point, FAN> Fan(Point at)
{
    std::array<Point, FAN> places{};
    for (std::size_t i = 0; i < FAN; ++i)
    {
        float const angle = SteeringRules::TWO_PI * static_cast<float>(i) / static_cast<float>(FAN);
        places[i] = SteeringRules::Add(at, SteeringRules::Scale(Point{std::cos(angle), std::sin(angle)}, AHEAD_YARDS));
    }
    return places;
}

struct Edge
{
    bool found = false;
    Point to{};
};

// The next point round an obstacle near the bot, away from the enemy; none once the bot is opposite it
inline Edge RoundEdge(FightCircleRules::Ring const& ring, Point at, Point enemy)
{
    if (ring.at.empty())
        return {};
    std::size_t const own = ring.Nearest(at);
    if (Yards(at, FightCoverRules::Flat(ring.at[own])) > EDGE_NEAR_YARDS)
        return {};
    FightCircleRules::Chaser chaser;
    chaser.id = 1;
    chaser.inSight = true;
    chaser.at = enemy;
    FightCircleRules::Guess guess;
    FightCircleRules::Follow(ring, guess, chaser, ring.along[own], 0);
    FightCircleRules::Walk const walk = FightCircleRules::Away(ring, guess, chaser, ring.along[own], 0.0f);
    if (walk.yards < LEG_LEAST_YARDS)
        return {};
    return {true, FightCoverRules::Flat(ring.On(ring.along[own] + walk.turn * std::min(walk.yards, EDGE_AHEAD_YARDS)))};
}

inline bool InReach(Enemy const& enemy, Point at) { return enemy.melee && Yards(enemy.at, at) <= enemy.reach; }

// Whether an enemy player attacks the bot, or a melee one could from where it stands
inline bool Attacked(Facts const& f, Point at)
{
    return std::any_of(f.enemies.begin(), f.enemies.end(), [at](Enemy const& enemy)
                       { return (enemy.attacks && !Wrong(Mutant::StandsStill)) || InReach(enemy, at); });
}

inline bool Keeps(Anchor const& anchor, bool sees, Point to, float spare)
{
    return !anchor.known || ((sees || Wrong(Mutant::LeavesSight)) &&
                             (Yards(to, anchor.at) <= anchor.reach - spare || Wrong(Mutant::LeavesReach)));
}

// Whether the straight way keeps out of an enemy's strike. One that reaches the bot already comes along: the way may
// lead past it but not to it
inline bool KeepsOff(Enemy const& enemy, Point at, Point to, float spare)
{
    if (!enemy.melee)
        return true;
    Point const from = SteeringRules::Sub(at, enemy.at);
    float const now = SteeringRules::Length(from);
    float const least = SteeringRules::SegmentMin(from, SteeringRules::Sub(to, enemy.at));
    return now <= enemy.reach ? least >= now - PASS_YARDS : least >= std::min(now, enemy.reach + spare);
}

// Invariants (a) and (d). `held`: the bot walks to it already, so it is asked for no spare
inline bool Serves(Facts const& f, Way const& way, Point at, bool held)
{
    if (held && Wrong(Mutant::KeepsLost))
        return true;
    if ((!way.floor && !Wrong(Mutant::WalksOffFloor)) || (way.shut && !Wrong(Mutant::WalksIntoShut)))
        return false;
    float const reach = held ? 0.0f : REACH_SPARE_YARDS;
    float const blade = held ? 0.0f : BLADE_SPARE_YARDS;
    return Keeps(f.patient, way.patientSees, way.to, reach) && Keeps(f.target, way.targetSees, way.to, reach) &&
           (Wrong(Mutant::WalksIntoBlade) || std::all_of(f.enemies.begin(), f.enemies.end(), [&](Enemy const& enemy)
                                                         { return KeepsOff(enemy, at, way.to, blade); }));
}

// What a place is worth, in yards, but for the turn to it
inline float Worth(Facts const& f, Way const& way, Point at)
{
    float away = AWAY_MOST_YARDS;
    for (Enemy const& enemy : f.enemies)
        if (enemy.melee && (enemy.attacks || InReach(enemy, at)))
            away = std::min(away, Yards(way.to, enemy.at));
    return away - LINE_COST_YARDS * static_cast<float>(way.shooters) + (way.edge ? EDGE_GAIN_YARDS : 0.0f);
}

// The turn to a place from the last direction, as its cosine; 1 without one
inline float TurnCosine(State const& state, Point at, Point to, std::uint32_t nowMs)
{
    if (!state.directionMs || nowMs - state.directionMs > KNOWN_MS)
        return 1.0f;
    Point const way = SteeringRules::Sub(to, at);
    float const length = std::max(0.001f, SteeringRules::Length(way));
    return (way.x * state.direction.x + way.y * state.direction.y) / length;
}

// The place to walk to next; null: none serves. Ahead calls it too
inline Way const* Choose(Facts const& f, State const& state, Point at, std::uint32_t nowMs)
{
    std::array<float, WAYS_MAX> worth{};
    std::array<float, WAYS_MAX> turn{};
    std::array<bool, WAYS_MAX> serves{};
    std::size_t const count = std::min(f.ways.size(), WAYS_MAX);
    bool const failed = state.failedMs && nowMs - state.failedMs < FAILED_MS;
    bool onward = false;
    for (std::size_t i = 0; i < count; ++i)
    {
        Way const& way = f.ways[i];
        serves[i] = Yards(at, way.to) >= LEG_LEAST_YARDS && !(failed && Yards(way.to, state.failed) <= FAILED_YARDS) &&
                    Serves(f, way, at, false);
        turn[i] = TurnCosine(state, at, way.to, nowMs);
        float const share = (1.0f - turn[i]) / 2.0f;
        worth[i] = Worth(f, way, at) - (Wrong(Mutant::TurnsBack) ? 0.0f : TURN_COST_YARDS * share);
        onward = onward || (serves[i] && turn[i] >= BACK_COSINE);
    }
    float best = -std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < count; ++i)
    {
        serves[i] = serves[i] && (!onward || turn[i] >= BACK_COSINE || Wrong(Mutant::TurnsBack));
        if (serves[i])
            best = std::max(best, worth[i]);
    }
    // Of the equal ones the smaller turn, then the first
    float const equal = Wrong(Mutant::TakesNoise) ? 0.0f : EQUAL_YARDS;
    float straightest = -1.0f;
    for (std::size_t i = 0; i < count; ++i)
        if (serves[i] && worth[i] >= best - equal)
            straightest = std::max(straightest, turn[i]);
    for (std::size_t i = 0; i < count; ++i)
        if (serves[i] && worth[i] >= best - equal && turn[i] >= straightest - EQUAL_TURN)
            return &f.ways[i];
    return nullptr;
}

// Asks the map about as few places as the choice needs: each counts as free until it is looked at, the best one is
// looked at next, and a best one that stays the best is the choice. `look(way)` writes what the map says of a way,
// false: not in this step. `ways` have `to`, `shut` and `edge`; a place not looked at serves nobody afterwards. Returns
// how many were looked at
template <typename Look>
std::size_t Ahead(Facts& f, std::span<Way> ways, State const& state, Point at, std::uint32_t nowMs, Look&& look)
{
    std::array<bool, WAYS_MAX> looked{};
    ways = ways.first(std::min(ways.size(), WAYS_MAX));
    for (Way& way : ways)
    {
        way.floor = way.patientSees = way.targetSees = true;
        way.shooters = 0;
    }
    f.ways = ways;
    std::size_t count = 0;
    while (Way const* const best = Choose(f, state, at, nowMs))
    {
        std::size_t const i = static_cast<std::size_t>(best - ways.data());
        if (looked[i] || !look(ways[i]))
            break;
        looked[i] = true;
        ++count;
    }
    for (std::size_t i = 0; i < ways.size(); ++i)
        ways[i].floor = ways[i].floor && (looked[i] || Wrong(Mutant::TakesUnlooked));
    return count;
}

// ---- When a bot of some skill begins ----

// The attack on the bot as it goes on: the blows of several enemies, and short calms between them, are one
struct Attack
{
    std::uint32_t sinceMs = 0;  // 0: none yet
    std::uint32_t lastMs = 0;
    std::uint32_t thoughtMs = 0;  // the bot last thought about walking
};

// Notes a step; true when the bot thinks about walking: an attack begins, or has gone on for long
inline bool Note(Attack& attack, bool attacked, std::uint32_t nowMs)
{
    if (!attacked)
        return false;
    nowMs = nowMs ? nowMs : 1;
    bool const begins = !attack.sinceMs || nowMs - attack.lastMs >= ATTACK_GAP_MS || Wrong(Mutant::DrawsAnew);
    if (begins)
        attack.sinceMs = nowMs;
    attack.lastMs = nowMs;
    bool const thinks = begins || nowMs - attack.thoughtMs >= ATTACK_LONG_MS;
    if (thinks)
        attack.thoughtMs = nowMs;
    return thinks;
}

// Whether the bot has had time to see the attack and the end of its last cast. `noticeMs`: how long it takes to notice;
// `foresight` 1 to 99, 0: full ability
inline bool Ready(Attack const& attack, std::uint32_t castMs, std::uint32_t noticeMs, std::uint8_t foresight,
                  std::uint32_t nowMs)
{
    if (Wrong(Mutant::WalksAtOnce))
        return true;
    float const share = foresight ? static_cast<float>(99 - std::min<std::uint8_t>(foresight, 99)) / 98.0f : 0.0f;
    float const wait = static_cast<float>(noticeMs) * (1.0f + (SLOW_TIMES - 1.0f) * share);
    return attack.sinceMs && static_cast<float>(nowMs - attack.sinceMs) >= wait &&
           (!castMs || nowMs - castMs >= SETTLE_MS);
}
}  // namespace FreeFeetRules

#endif
