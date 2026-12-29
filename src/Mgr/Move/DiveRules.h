/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DIVERULES_H
#define _PLAYERBOT_DIVERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "NearMoveRules.h"
#include "WaterRefusal.h"

// How a move goes on that has the bot or its point under water (water-movement WM7b). Game-free: MovementActions.cpp
// does what it says. Proven by tests/dive-rules-selftest.cpp.
namespace DiveRules
{
using BotMotionRules::Place;

#ifdef DIVE_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    LineOverRefusal,  // a refused way is swum in a line after all
    NoMemory,         // no refusal is kept
    ForEver,          // a refusal has no end
    OnePlace,         // only the last refusal is kept
    AnyLimit,         // a refusal by the breath left also holds for a caller that states its limit
    AnyStart,         // a refusal holds wherever the bot is
    AnyBound,         // a way too dear for one caller is refused to all
    RowEachTick,      // a dive's row is written again at every look
    AnyPurpose        // a bot under water without an order there counts as a dive
};
inline Mutant mutant = Mutant::None;
#define DIVE_MUTANT(which) (mutant == Mutant::which)
#else
#define DIVE_MUTANT(which) false
#endif

// What the core's search through the water said
enum class Search : std::uint8_t
{
    Found,
    Refused,  // the boxes know the water, and no way leads there
    Unknown   // no boxes there: the search knows nothing of this water
};

enum class Course : std::uint8_t
{
    Way,   // the search's way
    Line,  // straight through the water
    Mesh,  // a way over the floor and over the water: one end is not under water
    None
};

// The straight line stands in only where there are no boxes. lineIsClear is asked only then: it costs sight checks
template <class LineIsClear>
Course Choose(Search search, bool bothUnder, LineIsClear const& lineIsClear)
{
    if (search == Search::Found)
        return Course::Way;

    if (search == Search::Refused && !DIVE_MUTANT(LineOverRefusal))
        return Course::None;

    if (lineIsClear())
        return Course::Line;

    return bothUnder ? Course::None : Course::Mesh;
}

// The refusals a bot does not ask again for a moment: an action gives its order every tick, and a refused search
// through the water can cost milliseconds. Several, because an action can try several points in turn
class Refusals
{
public:
    // As the core's chase and follow keep theirs
    static constexpr std::uint32_t KEPT_MS = Acore::WaterWay::RefusedWay::KEPT_MS;
    static constexpr float SAME_POINT_YARDS = Acore::WaterWay::RefusedWay::SAME_GOAL_YARDS;
    static constexpr float SAME_START_YARDS = Acore::WaterWay::RefusedWay::SAME_START_YARDS;
    static constexpr std::size_t KEPT = 8;

    // statesLimit: the caller states how far the bot may swim; without it the limit is the bot's breath.
    // bound: the dearest way the caller takes, 0 for any
    bool Holds(std::uint32_t mapId, Place const& from, Place const& to, bool statesLimit, float bound,
               std::uint32_t nowMs) const
    {
        return Held(mapId, from, to, statesLimit, bound, nowMs) != nullptr;
    }

    // The same with the word of the refusal (Note's); nullptr: none is held
    char const* Held(std::uint32_t mapId, Place const& from, Place const& to, bool statesLimit, float bound,
                     std::uint32_t nowMs) const
    {
        if (DIVE_MUTANT(NoMemory))
            return nullptr;

        auto const found = std::find_if(
            _kept.begin(), _kept.end(),
            [&](std::optional<Refusal> const& refusal)
            {
                return refusal && refusal->mapId == mapId &&
                       (refusal->statesLimit == statesLimit || DIVE_MUTANT(AnyLimit)) &&
                       (refusal->bound <= 0.0f || (bound > 0.0f && bound <= refusal->bound) || DIVE_MUTANT(AnyBound)) &&
                       (nowMs - refusal->atMs < KEPT_MS || DIVE_MUTANT(ForEver)) &&
                       NearMoveRules::Apart(refusal->to, to) < SAME_POINT_YARDS &&
                       (NearMoveRules::Apart(refusal->from, from) < SAME_START_YARDS || DIVE_MUTANT(AnyStart));
            });
        return found == _kept.end() ? nullptr : (*found)->word;
    }

    // bound: the caller's, when the way was refused only as dearer than that; 0: no caller gets a way. word: a literal
    void Note(std::uint32_t mapId, Place const& from, Place const& to, bool statesLimit, float bound,
              std::uint32_t nowMs, char const* word = "")
    {
        _kept[_next] = Refusal{from, to, mapId, nowMs, bound, statesLimit, word};
        _next = DIVE_MUTANT(OnePlace) ? 0 : (_next + 1) % KEPT;
    }

private:
    struct Refusal
    {
        Place from;
        Place to;
        std::uint32_t mapId = 0;
        std::uint32_t atMs = 0;
        float bound = 0.0f;
        bool statesLimit = false;
        char const* word = "";
    };
    std::array<std::optional<Refusal>, KEPT> _kept{};
    std::size_t _next = 0;
};

// The bot's dive: a stay under water that an order leads to, from the head under to the head out again (WM8b)
struct Dive
{
    bool ordered = false;  // the last order ends under water
    Place start{};         // and goes under here
    std::uint32_t mapId = 0;
    bool reached = false;  // the walk's holder says that the bot is there
    bool down = false;     // the rows written
    bool there = false;
    bool filling = false;  // the bot waits for a full breath before it goes under
};

enum class Row : std::uint8_t
{
    None,
    Down,
    There,
    Up
};

// The row that is due, and the dive after it. Asked every tick
inline Row NextRow(Dive& dive, bool under)
{
    if (!under)
    {
        bool const was = dive.down;
        if (was)
            dive.ordered = false;  // the next dive has its own order
        dive.down = dive.there = dive.reached = false;
        return was ? Row::Up : Row::None;
    }

    if (!dive.down)
    {
        if (!dive.ordered && !dive.reached && !DIVE_MUTANT(AnyPurpose))
            return Row::None;
        dive.down = !DIVE_MUTANT(RowEachTick);
        return Row::Down;
    }

    if (!dive.reached || dive.there)
        return Row::None;
    dive.there = true;
    return Row::There;
}

// This near the place where its way goes under a bot comes off its mount, and stays off it
constexpr float OFF_MOUNT_YARDS = 15.0f;

inline bool NearStart(Dive const& dive, std::uint32_t mapId, Place const& at)
{
    return dive.ordered && dive.mapId == mapId && NearMoveRules::Apart(dive.start, at) <= OFF_MOUNT_YARDS;
}
}  // namespace DiveRules

#undef DIVE_MUTANT

#endif
