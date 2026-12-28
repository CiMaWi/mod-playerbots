/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BREATHRULES_H
#define _PLAYERBOT_BREATHRULES_H

#include <algorithm>
#include <cstdint>
#include <optional>

// Water movement WM2: a bot leaves for air when the breath left covers the way to air plus a margin, and stays there
// until its breath is full. Header-only and free of game types so tests/breath-rules-selftest.cpp checks it
namespace Breath
{
// Kept over the way to air: the check's interval, a turn of the move and a way longer than the straight line
constexpr std::uint32_t MARGIN_MS = 5000;

enum class Order : std::uint8_t
{
    None,  // nothing to do with breath
    Up,    // swim to air now
    Hold,  // at air: stay until the breath is full
    Done   // the breath is full (or the bot needs none): the hold ends
};

struct Reading
{
    std::optional<std::uint32_t> leftMs;  // none: full again, or the bot needs no breath
    bool under = false;                   // the head is under water
    bool holding = false;                 // the last order was Up or Hold
    float yardsToAir = 0.0f;
    float swimSpeed = 0.0f;  // yards per second
};

#ifdef BREATH_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    LeavesTooLate,   // leaves when the breath left is the margin only: the way to air is not counted
    LeavesAirEarly,  // the hold ends as soon as the head is out
    BindsBreather    // no breath left read counts as none left
};
inline Mutant mutant = Mutant::None;
#endif

// The time of the way to air; a speed under 1 yd/s counts as 1
inline std::uint32_t WayMs(float yards, float speed)
{
    return static_cast<std::uint32_t>(std::max(yards, 0.0f) * 1000.0f / std::max(speed, 1.0f));
}

inline Order Decide(Reading const& reading)
{
    std::optional<std::uint32_t> left = reading.leftMs;
    std::uint32_t wayMs = WayMs(reading.yardsToAir, reading.swimSpeed);
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::BindsBreather && !left)
        left = 0;
    if (mutant == Mutant::LeavesTooLate)
        wayMs = 0;
#endif
    if (reading.holding)
    {
        if (!left)
            return Order::Done;
        if (reading.under)
            return Order::Up;
#ifdef BREATH_MUTANTS
        if (mutant == Mutant::LeavesAirEarly)
            return Order::Done;
#endif
        return Order::Hold;
    }
    // A bot with its head out refills: only one that is under leaves
    if (reading.under && left && *left <= wayMs + MARGIN_MS)
        return Order::Up;
    return Order::None;
}
}  // namespace Breath

#endif
