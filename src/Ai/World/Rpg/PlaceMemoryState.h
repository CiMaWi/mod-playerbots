/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACEMEMORYSTATE_H
#define _PLAYERBOT_PLACEMEMORYSTATE_H

#include <cstdint>
#include <optional>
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
    RateIgnored,  // a place is taken below the bot's own rate
    HoldIgnored,  // a gathering under way is weighed against every place again
    MixedStays    // a lap of mixed ways, known only by its estimate, stays beside the place chosen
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
    double coins{0.0};    // the kills' money and the goods sold as looted, received at once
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

struct Haul
{
    std::uint32_t item{0};
    std::uint32_t units{0};
};

// A greedy bot's gather status as its memory notes it (economy EC36b, NewRpgInfo::DoGather, PlaceFeed.h)
struct Visit
{
    bool kept{false};
    Key key;                 // way None: a lap of mixed ways, which no memory holds
    std::uint32_t atMs{0};   // the bot came to its first stop; 0: still on the way there
    double coins{0.0};       // the money of the kills and of goods sold as looted
    bool remembered{false};  // the place had a measured rate as the status began
    std::vector<Haul> haul;
};

// What the planner's job reads of a bot's memory (Planner::Snapshot::places), copied on the bot's map thread. Greed 0
// or less: nothing else is filled
struct View
{
    float greed{0.0f};
    double ownRate{0.0};  // copper per minute (WorldTravel::CurrentRates)
    std::uint32_t now{0};
    std::vector<std::uint32_t> stalledZones;  // a gathering there ended for danger (the book of failures)
    std::uint32_t goalStop{0};    // the first stop of the gather goal under way or behind an interlude; 0: none
    std::optional<Key> underWay;  // the place of the gather status that runs
    Memory memory;

    bool Reads() const { return greed > 0.0f; }
};
}  // namespace GatherPlaces

#endif
