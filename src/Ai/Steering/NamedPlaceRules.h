/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NAMEDPLACERULES_H
#define _PLAYERBOT_NAMEDPLACERULES_H

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "FightCoverRules.h"

// A place that somebody else names for the bot (positioning INTERFACE.md §1.11, VP16b): a flag, a base. Whose it is,
// when it is over, and whether the bot is at it. Where the bot stands there is FightStandRules' (Watched::Spot). The
// place is the owner's own knowledge: nothing here reads a unit. Game-free, std only, no allocation. Proven by
// tests/fight-stand-selftest.cpp.
namespace NamedPlaceRules
{
using FightCoverRules::Cell;

constexpr float LEAST_YARDS = 3.0f;   // the smallest radius: the bot rests half a yard round its stand
constexpr float BACK_YARDS = 60.0f;   // so far off the bot goes back by itself; farther the walk is its owner's
constexpr float STOREY_YARDS = 5.0f;  // at the place, not a storey over or under it
constexpr float SAME_YARDS = 0.5f;    // handed in again so near it is the same place
constexpr float SLIDE_YARDS = 3.0f;   // ... and so near its owner has only moved it: the bot is not begun anew
constexpr std::uint32_t COMING_MS = 30000;  // [E] so long on its way outside a fight, then it is the owner's walk

#ifdef FIGHT_STAND_RULES_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    OutlivesMap,    // a place is kept on another map or in another battleground
    OutlivesDeath,  // ... and by a dead bot
    LastWins,       // another owner's place replaces the first one's
    OthersEnd,      // anybody ends it
    ThereUnseen,    // the bot is at a place it does not see
    ThereBelow,     // ... or on the storey under it
    ComesForever,   // a bot that never arrives is told as on its way for good
    LateInFight,    // the time of a fight or a rest counts as time on the way
    SlidesFar       // a place elsewhere counts as the old one, moved
};
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#define NAMED_PLACE_WRONG(which) Wrong(Mutant::which)
#else
#define NAMED_PLACE_WRONG(which) false
#endif

struct Named
{
    Cell spot;
    float radius = 0.0f;
    bool hasWatch = false;
    Cell watch;
};

// A place in force
struct Hold
{
    Named place;
    std::uint8_t owner = 0;
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    std::uint32_t comingMs = 0;  // on its way since then; 0: there, or something goes first
};

// What an owner is told
enum class Holding : std::uint8_t
{
    None,    // no place of this owner's is in force: never handed in, taken back, or lost with the map or a death
    Away,    // too far off, no way there, or on its way for COMING_MS: the owner walks the bot to the place
    Coming,  // the bot is not there: on its way, or a fight has it
    There    // within the radius, with the place in sight
};

inline float Yards(Cell a, Cell b) { return std::hypot(a.x - b.x, a.y - b.y); }

inline Named Tidy(Named place)
{
    place.radius = std::max(place.radius, LEAST_YARDS);
    return place;
}

inline bool Same(Named const& a, Named const& b)
{
    return FightCoverRules::Apart(a.spot, b.spot) < SAME_YARDS && a.radius == b.radius && a.hasWatch == b.hasWatch &&
           (!a.hasWatch || FightCoverRules::Apart(a.watch, b.watch) < SAME_YARDS);
}

// The same owner's place, moved a little or with another radius or approach: it judges what the bot holds
inline bool Slides(Named const& a, Named const& b)
{
    return FightCoverRules::Apart(a.spot, b.spot) <= SLIDE_YARDS || NAMED_PLACE_WRONG(SlidesFar);
}

// On the place's storey
inline bool Level(Cell a, Cell b) { return std::fabs(a.z - b.z) <= STOREY_YARDS || NAMED_PLACE_WRONG(ThereBelow); }

// Hold::comingMs after a step; `waits`: the bot is there or farther off than it goes itself, or a fight or a rest goes
// first
inline std::uint32_t ComingSince(std::uint32_t sinceMs, bool waits, std::uint32_t nowMs)
{
    if (waits && !NAMED_PLACE_WRONG(LateInFight))
        return 0;
    return sinceMs ? sinceMs : std::max<std::uint32_t>(nowMs, 1);
}

// Something keeps it off for good, a creature's reach over the place for one: its owner has to know
inline bool Late(std::uint32_t sinceMs, std::uint32_t nowMs)
{
    return sinceMs && nowMs - sinceMs >= COMING_MS && !NAMED_PLACE_WRONG(ComesForever);
}

// The bot has left what the place belongs to, or died: nobody has to take it back
inline bool Over(Hold const& hold, bool alive, std::uint32_t mapId, std::uint32_t instanceId)
{
    bool const elsewhere = hold.mapId != mapId || hold.instanceId != instanceId;
    return (!alive && !NAMED_PLACE_WRONG(OutlivesDeath)) || (elsewhere && !NAMED_PLACE_WRONG(OutlivesMap));
}

// Whether this owner may hand one in: the first one wins until it takes its own back
inline bool MayName(Hold const* hold, std::uint8_t owner)
{
    return !hold || hold->owner == owner || NAMED_PLACE_WRONG(LastWins);
}

inline bool MayEnd(Hold const* hold, std::uint8_t owner)
{
    return hold && (hold->owner == owner || NAMED_PLACE_WRONG(OthersEnd));
}

// `seen`: the bot saw the place at its last look. `wayless`: its last try to go back found no way, or it
// is Late
inline Holding HoldingOf(Named const& place, Cell bot, bool seen, bool wayless)
{
    float const yards = Yards(bot, place.spot);
    if (yards <= place.radius && Level(bot, place.spot) && (seen || NAMED_PLACE_WRONG(ThereUnseen)))
        return Holding::There;
    return yards > BACK_YARDS || wayless ? Holding::Away : Holding::Coming;
}
#undef NAMED_PLACE_WRONG
}  // namespace NamedPlaceRules

#endif
