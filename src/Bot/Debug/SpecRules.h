/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SPECRULES_H
#define _PLAYERBOT_SPECRULES_H

#include <cstdint>

// Groups and guilds WS17g: when a bot's main talent tab is worth a `Spec` row. Game-free (K6): the hooks read the
// tab and the points spent and keep the last written tab on the player.
namespace SpecRules
{
// What the hook read: the points spent in the active spec (all three tabs) and the main tab (0..2)
struct Reading
{
    uint32_t spent = 0;
    uint8_t tab = 0;
};

// No tab written yet in this login
constexpr int NO_LAST = -1;

struct Verdict
{
    bool write = false;
    int newLast = NO_LAST;
};

// A row when points are spent and the tab was not written yet (the first reading: every login) or differs from the
// last one written (a respec to another tab). No points spent (a bot without talents, or a reset in progress)
// writes nothing and leaves `last` alone, so relearning the same spec after a reset writes no second row and a
// different one does.
inline Verdict Changed(int last, Reading const& reading)
{
    Verdict verdict;
    verdict.newLast = last;
    if (reading.spent == 0)
        return verdict;
    if (last == NO_LAST || last != int(reading.tab))
    {
        verdict.write = true;
        verdict.newLast = int(reading.tab);
    }
    return verdict;
}

// The row's amount: class and level in one number (class * 256 + level)
inline int64_t Amount(uint8_t classId, uint8_t level) { return int64_t(classId) * 256 + level; }
}  // namespace SpecRules

#endif
