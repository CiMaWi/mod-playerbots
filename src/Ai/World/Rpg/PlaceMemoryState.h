/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACEMEMORYSTATE_H
#define _PLAYERBOT_PLACEMEMORYSTATE_H

#include <cstdint>
#include <vector>

#include "GatherRateTypes.h"

// The data of a bot's memory of the places it earned at (PlaceMemoryRules.h). It is the bot's own: GatherRate is
// shared by all bots, Gather::Memory holds respawns. Times are the bot's online minutes.
namespace GatherPlaces
{
// Negative controls of the selftest; None in the server
enum class Fault : std::uint8_t
{
    None,
    CreditTwice,   // a sale leaves the units waiting
    NoFade,        // old sessions weigh as much as new ones
    NoBound,       // no place gives way
    GreedIgnored,  // every bot reads its memory
    SickIgnored,
    StallIgnored,
    SkillIgnored,
    RateIgnored  // a place is taken below the bot's own rate
};

// A place: a zone and a way; a creature place is one creature entry's, the others have entry 0
struct Key
{
    std::uint32_t zone{0};
    GatherRate::Way way{GatherRate::Way::None};
    std::uint32_t entry{0};

    friend bool operator==(Key const&, Key const&) = default;
};

// The sums over the place's sessions, each session at its weight (PlaceMemoryRules.h, Fade)
struct Place
{
    Key key;
    double minutes{0.0};
    double coins{0.0};    // the kills' money, received at once
    double copper{0.0};   // what the settled units fetched
    double units{0.0};    // the units taken
    double settled{0.0};  // of those, sold or given up
    std::uint32_t foundAt{0};
    std::uint32_t lastAt{0};
};

// Units of one item from one session that no sale has settled
struct Waiting
{
    Key key;
    std::uint32_t item{0};
    std::uint32_t units{0};
    double weight{1.0};  // the session's weight in the place's sums
    std::uint32_t at{0};
};

struct Memory
{
    std::vector<Place> places;
    std::vector<Waiting> waiting;  // oldest first
    Fault fault{Fault::None};
};
}  // namespace GatherPlaces

#endif
