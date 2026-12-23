/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STEERINGRANKS_H
#define _PLAYERBOT_STEERINGRANKS_H

#include <cstddef>
#include <cstdint>

#include "SteeringRaw.h"
#include "SteeringRules.h"

// The steering layer's one rank table (INTERFACE.md §5). A plan that adds a source adds its rows here and says in its
// notes why they sit where they sit; no rank is written as a number anywhere else.
namespace Steering
{
// The parts of the AI that add entries; each owns its entries and sees its own part of the report
enum class Source : std::uint8_t
{
    Test,       // the as-steer scenario's source (AS5d)
    Flight,     // the flight from a lost fight (AS11b, INTERFACE.md §19.2)
    Walk,       // the walk's way round a creature (AS18, INTERFACE.md §19.7)
    Recover,    // the recovery's stay while a creature is near (AS15, AS.56, INTERFACE.md §19.5)
    Fight,      // a fight's place, computed at each of the layer's steps (CF13c, PHASES-D-E.md FP1; FightPlaceRules.h)
    Shift,      // movement in a fight because of a creature not in it (AU11, awareness-4 INTERFACE.md §1)
    Stand,      // where the bot stands against enemy players (positioning VP14a, INTERFACE.md §1; FightStandRules.h)
    PvpFlight,  // the flight from enemy players (world PvP WP63; FleeEntries.h)
    Count
};

// Highest first: a break of a row is never bought by a row below it
enum class Rank : std::uint8_t
{
    TestKeepOut,    // Source::Test: out of a unit's reach, above its hold-still (as-steer hold-range, hold-still)
    TestHoldStill,  // Source::Test: hold still, in the middle (as-steer hold-still)
    // A fight's place (CF13b, PHASES-D-E.md FP5; FightPlaceRules.h). The two above the default wake the AI when broken:
    FightDanger,     // out of each harmful area near the bot: above all but the tests, so no creature keeps it in fire
    FightHold,       // stand while its own cast prepares or a channel runs: a fresh creature's reach breaks no cast
    DefaultKeepOut,  // the layer's own: farther than a creature's aggro reach plus the margin (INTERFACE.md §4)
    // The flight's rows (AS.26, §19.1), below the default so a flight pulls no fresh creature, and in AS.27's order.
    // Two sources state them, each its own entries: Flight from creatures, PvpFlight from enemy players
    FlightHome,   // away from each chaser's home (the reset is the goal, so it outranks the reach), or from each player
    FlightReach,  // farther than each chaser's strike reach: broken while a faster chaser keeps up (AS.25); or than the
                  // reach of an enemy player who is not in the fight
    FlightTrail,  // near the way the bot came, or the way out the look round found: the direction, lowest, so it never
                  // buys a break of the two above
    // Source::Recover (AS15, AS.30): stay within about 2 yd of where the bot rested; below the default keep-out and
    // the flight's rows, so a creature that comes near moves the bot out of its reach and nothing pulls it back in
    Recover,
    // Source::Shift (AU11; FightShiftRules.h): a lead's point, or the reach region a ranged bot keeps between casts.
    // Below the default keep-out, the flight and recovery: it walks into no creature's reach to leave another's;
    // above the fight's reach, which would buy a lead's step back
    FightShift,
    // Source::Stand, Behind: out of one enemy's sight until its cast is over. Above the reach, which it gives up for
    // that long; below the default keep-out, so no creature is woken for it (positioning INTERFACE.md §1.7)
    StandHide,
    // The fight's goals, below the default, the flight's rows and recovery, so a fight wakes no fresh creature:
    FightReach,    // within the role's reach of the target (a healer's: the patient), also while in it (I-FP5)
    FightKeepLow,  // keep-outs that together cover the reach region, re-ranked under it: the target stays reachable
    FightPlace,    // behind the target, or the enemy turned from the group (tank): never bought by leaving the reach
    FightBack,     // out of the enemy's reach while that gains: the lowest of the fight's, place and reach come first
    // Source::Stand, Near: a place with the anchor in sight and an exit close by. Below all of the fight's rows: the
    // place is chosen so that it breaks none of them, and a step back wins
    StandNear,
    TestBand,   // Source::Test: a band to a unit (as-steer band); below the default, so it pulls no creature
    TestPlace,  // Source::Test: a place to go, below the default keep-out so pass-wanderer takes no fight
    Walk,       // Source::Walk: follow the way the bot was on; lowest, so it never buys a break above (AS.32)
    Count
};

static_assert(static_cast<std::size_t>(Rank::Count) <= SteeringRules::RANKS_MAX, "the rule holds RANKS_MAX ranks");

// The wake's mark (INTERFACE.md §9): an entry of this rank or a higher one that breaks wakes the bot's AI. The
// keep-outs sit above it; a goal below it (a band, a place) is broken whenever the bot is on its way and wakes nothing
constexpr Rank WAKE_RANK = Rank::DefaultKeepOut;

constexpr std::uint8_t RankValue(Rank rank) { return static_cast<std::uint8_t>(rank); }
constexpr std::uint8_t SourceValue(Source source) { return static_cast<std::uint8_t>(source); }

constexpr std::uint32_t SourceBit(Source source) { return 1u << SourceValue(source); }
constexpr std::uint32_t FIGHT_SOURCES = SourceBit(Source::Fight) | SourceBit(Source::Shift) | SourceBit(Source::Stand);

// Whether the bot flees by the layer, from creatures or from enemy players: the fight's sources give way to both, and
// neither looks for players to keep away from beside its own entries
inline bool HoldsFlight(SteeringRules::List const& list)
{
    return SteeringRules::Holds(list, SourceValue(Source::Flight)) ||
           SteeringRules::Holds(list, SourceValue(Source::PvpFlight));
}

// Whether only the fight's own sources hold entries, Fight, Shift and Stand, or none does (FP3): then the bot's own
// move, turn or stop goes through and the sources wait for it; beside any other source it is refused. A bot behind
// cover (StandHide) refuses it too: that walk would lead it out into the cast
inline bool OnlyFightSources(SteeringRules::List const& list)
{
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.entries[i].rank == RankValue(Rank::StandHide))
            return false;
    return SteeringRules::OnlySources(list, FIGHT_SOURCES);
}

inline bool IsWalk(Raw raw)
{
#ifdef STEERING_RULES_MUTANTS
    if (SteeringRules::mutant == SteeringRules::Mutant::OrderIsNoWalk)
        return raw == Raw::Move;
#endif
    return raw != Raw::Turn;
}

// The refusal by kind: SteeringRules::RefusesRaw, but an order goes before a hide. `hides`: the bot is behind cover,
// also in a step in which its place was shut and no entry says so
inline bool RefusesRaw(SteeringRules::List const& list, bool watching, Raw raw, bool hides = false)
{
    bool fightOnly = OnlyFightSources(list) && !hides;
    bool order = raw == Raw::Order;
#ifdef STEERING_RULES_MUTANTS
    order = order && SteeringRules::mutant != SteeringRules::Mutant::OrderRefused;
#endif
    fightOnly = fightOnly || (order && SteeringRules::OnlySources(list, FIGHT_SOURCES));
    return SteeringRules::RefusesRaw(SteeringRules::Active(list) || hides, watching, fightOnly);
}
}  // namespace Steering

#endif
