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
    AnyBound          // a way too dear for one caller is refused to all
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
    static constexpr std::uint32_t KEPT_MS = 5000;
    static constexpr float SAME_POINT_YARDS = 2.0f;
    static constexpr float SAME_START_YARDS = 5.0f;
    static constexpr std::size_t KEPT = 8;

    // statesLimit: the caller states how far the bot may swim; without it the limit is the bot's breath.
    // bound: the dearest way the caller takes, 0 for any
    bool Holds(std::uint32_t mapId, Place const& from, Place const& to, bool statesLimit, float bound,
               std::uint32_t nowMs) const
    {
        if (DIVE_MUTANT(NoMemory))
            return false;

        return std::any_of(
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
    }

    // bound: the caller's, when the way was refused only as dearer than that; 0: no caller gets a way
    void Note(std::uint32_t mapId, Place const& from, Place const& to, bool statesLimit, float bound,
              std::uint32_t nowMs)
    {
        _kept[_next] = Refusal{from, to, mapId, nowMs, bound, statesLimit};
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
    };
    std::array<std::optional<Refusal>, KEPT> _kept{};
    std::size_t _next = 0;
};
}  // namespace DiveRules

#undef DIVE_MUTANT

#endif
