/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BREATHRULES_H
#define _PLAYERBOT_BREATHRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

// Water movement WM2: a bot leaves for air when the breath left covers the way to air plus a margin, and stays there
// until its breath is full. Header-only and free of game types so tests/breath-rules-selftest.cpp checks it
namespace Breath
{
// Kept over the way to air: the check's interval, a turn of the move and a way longer than the straight line
constexpr std::uint32_t MARGIN_MS = 5000;
// What a bot does at its end under water (loot, a talk), kept free of the swim there and back
constexpr std::uint32_t TASK_MS = 10000;
// With the head out the breath comes back this many times as fast as it goes (the server's rule)
constexpr std::uint32_t REFILL_RATE = 10;
// The breath of a bot under water is never looked at sooner again than this
constexpr std::uint32_t LOOK_MS = 250;
// A bot that has stood this long under water with nothing to do swims up
constexpr std::uint32_t IDLE_MS = 10000;
// WM19, a tuning value: a time without air over one in this many of a full breath is long, and the bot drinks before
constexpr std::uint32_t LONG_SHARE = 3;
// As the last resort a bot takes its breath when what is left exceeds the way to air by no more than this: some breath
// must be left, for an aura that comes as the timer runs out may not stop the damage. Under MARGIN_MS: a bot that left
// in time and swims on does not get there
constexpr std::uint32_t LAST_MS = 1500;
// The druid's water form, which is not to be had out of the water
constexpr std::uint32_t FORM_SPELL = 1066;
// Water breathing that is cast: warlock, shaman, druid water form. It comes before the item (WM.12)
constexpr std::array<std::uint32_t, 3> CAST_SPELLS = {5697, 131, FORM_SPELL};
// The undead's longer breath: it needs no item either, but nothing is cast
constexpr std::uint32_t RACE_SPELL = 5227;

enum class Order : std::uint8_t
{
    None,  // nothing to do with breath
    Up,    // swim to air now
    Idle,  // nothing keeps the bot under water: swim up
    Hold,  // at air: stay until the breath is full
    Done,  // the breath is full (or the bot needs none): the hold ends
    Take   // WM19: the breath left no longer covers the way to air: the bot's spell or item now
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
    BindsBreather,   // no breath left read counts as none left
    NoTask,          // the dive's limit leaves no time for the task
    OneWay,          // the dive's limit does not count the way back to air
    FillsAnywhere,   // the bot stands still for its breath however far the dive is
    LooksLate,       // the next look does not count that the way to air grows meanwhile
    IdleAtOnce,      // a bot that has stood for a moment swims up
    IdleKeepsCount,  // something to do does not start the idle time anew
    DrinksShort,     // every dive is long
    TakesLate,       // the last resort waits until the breath left is the way to air alone
    TakesEarly,      // the last resort comes where the bot would still surface in time
    NoFights,        // the fights on the way take no time
    DryFight         // a fight in a dry room counts
};
inline Mutant mutant = Mutant::None;
#endif

// The time of the way to air; a speed under 1 yd/s counts as 1
inline std::uint32_t WayMs(float yards, float speed)
{
    return static_cast<std::uint32_t>(std::max(yards, 0.0f) * 1000.0f / std::max(speed, 1.0f));
}

// The yards a bot may swim to an end under water in one full breath: there, the task, back to air and the margin. The
// way back is taken as long as the way there, for the bot knows that one
inline float DiveYards(std::uint32_t fullMs, float speed)
{
    std::uint32_t kept = MARGIN_MS + TASK_MS;
    float ways = 2.0f;
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::NoTask)
        kept = MARGIN_MS;
    if (mutant == Mutant::OneWay)
        ways = 1.0f;
#endif
    return fullMs > kept ? static_cast<float>(fullMs - kept) / 1000.0f * speed / ways : 0.0f;
}

// The yards a bot may swim up from where it is, with the breath it has left
inline float RiseYards(std::uint32_t leftMs, float speed)
{
    return leftMs > MARGIN_MS ? static_cast<float>(leftMs - MARGIN_MS) / 1000.0f * speed : 0.0f;
}

// Whether a bot waits for its breath before it goes on to a dive: not while the way there gives the time
inline bool FillsFirst(std::optional<std::uint32_t> leftMs, std::uint32_t fullMs, bool under, float yardsToDive,
                       float speed)
{
    if (!leftMs || under || *leftMs >= fullMs)
        return false;
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::FillsAnywhere)
        return true;
#endif
    return (fullMs - *leftMs) / REFILL_RATE > WayMs(yardsToDive, speed);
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

// A piece of a way: a dive, or a dry stretch where the breath refills
struct Piece
{
    bool dive = false;
    float yards = 0.0f;
    std::uint32_t fights = 0;  // the creatures met on it
};

// The longest time without air a way asks: one dive's swim, its fights and, at a way that ends under water, the task
inline std::uint32_t AirMs(std::span<Piece const> way, float speed, std::uint32_t fightMs, bool endsUnder)
{
    std::uint32_t longest = 0;
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < way.size(); ++i)
    {
        Piece const& piece = way[i];
        std::uint32_t fights = piece.fights * fightMs;
#ifdef BREATH_MUTANTS
        if (mutant == Mutant::NoFights)
            fights = 0;
        if (mutant == Mutant::DryFight && !piece.dive)
        {
            sum += fights;
            continue;
        }
#endif
        if (!piece.dive)
        {
            sum = 0;
            continue;
        }
        sum += WayMs(piece.yards, speed) + fights + (endsUnder && i + 1 == way.size() ? TASK_MS : 0u);
        longest = std::max(longest, sum);
        sum = 0;
    }
    return longest;
}

// Whether a bot under water, or one that goes under, takes its breathing before the way: a long one, and from under
// water one that the breath left does not cover
inline bool TakesBefore(std::uint32_t airMs, std::uint32_t fullMs, std::uint32_t leftMs, bool under)
{
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::DrinksShort && airMs)
        return true;
#endif
    return airMs > fullMs / LONG_SHARE || (under && airMs && airMs + MARGIN_MS > leftMs);
}

// The last resort: the breath left no longer covers the way to air
inline bool TakesLast(Reading const& reading)
{
    if (!reading.under || !reading.leftMs)
        return false;

    std::uint32_t spare = LAST_MS;
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::TakesLate)
        spare = 0;
    if (mutant == Mutant::TakesEarly)
        spare = MARGIN_MS;
#endif
    return *reading.leftMs <= WayMs(reading.yardsToAir, reading.swimSpeed) + spare;
}

// The wait until TakesLast can first hold, for a bot on its way up: at least LOOK_MS
inline std::uint32_t LastLookMs(Reading const& reading)
{
    std::uint32_t const needed = WayMs(reading.yardsToAir, reading.swimSpeed) + LAST_MS;
    return reading.leftMs && *reading.leftMs > needed ? std::max(*reading.leftMs - needed, LOOK_MS) : LOOK_MS;
}

// The start of the time the bot has stood under water with nothing to do; 0: it does not. idle: under water, alive,
// out of combat, not moving, no cast, no loot open
inline std::uint32_t IdleSince(std::uint32_t sinceMs, bool idle, std::uint32_t nowMs)
{
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::IdleKeepsCount && sinceMs)
        return sinceMs;
#endif
    if (!idle)
        return 0;
    return sinceMs ? sinceMs : std::max(nowMs, 1u);
}

// The time left until such a bot swims up; 0: now
inline std::uint32_t IdleLeftMs(std::uint32_t sinceMs, std::uint32_t nowMs)
{
    std::uint32_t wait = IDLE_MS;
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::IdleAtOnce)
        wait = 0;
#endif
    std::uint32_t const stood = nowMs - sinceMs;
    return stood < wait ? wait - stood : 0;
}

// How long the bot may wait for its next look at the breath and still leave in time; the greatest number: the breath
// asks for no look. At the worst it swims away from air, and the way back grows as fast as the breath goes
inline std::uint32_t NextLookMs(Reading const& reading)
{
    if (!reading.leftMs || !reading.under || reading.holding)
        return std::numeric_limits<std::uint32_t>::max();

    std::uint32_t const needed = WayMs(reading.yardsToAir, reading.swimSpeed) + MARGIN_MS;
    std::uint32_t share = 2;
#ifdef BREATH_MUTANTS
    if (mutant == Mutant::LooksLate)
        share = 1;
#endif
    return *reading.leftMs > needed ? std::max((*reading.leftMs - needed) / share, LOOK_MS) : LOOK_MS;
}
}  // namespace Breath

#endif
