/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTRUNERULES_H
#define PLAYERBOTS_DEATHKNIGHTRUNERULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// What a death knight's row may ask of the runes (class combat KC20c-1, KC.x3). The cast gate already counts the ready
// runes of the present kind, death runes included, so most rune rows ask nothing. A row asks only where a cheap strike
// would take a death rune a two-rune strike wants, or a one-rune filler would break a pair. A slot is judged by the
// kind it has now: a blood slot turned into a death rune is no blood rune. Pure: DKTriggers.cpp reads the bot's slots,
// the selftest spec-death-knight decides them
namespace deathknight::RuneRules
{
constexpr std::size_t SLOTS = 6;
// The core's RuneType (checked in DKTriggers.cpp)
constexpr std::uint8_t BLOOD = 0;
constexpr std::uint8_t UNHOLY = 1;
constexpr std::uint8_t FROST = 2;
constexpr std::uint8_t DEATH = 3;

struct Slot
{
    std::uint8_t kind = BLOOD;     // the kind it has now
    std::uint32_t cooldownMs = 0;  // 0: ready
};
using Slots = std::array<Slot, SLOTS>;

// Ready runes of a kind, death runes not counted for another kind
constexpr std::size_t Ready(Slots const& slots, std::uint8_t kind)
{
    std::size_t count = 0;
    for (Slot const& slot : slots)
        if (slot.kind == kind && !slot.cooldownMs)
            ++count;
    return count;
}

constexpr bool PairReady(Slots const& slots, std::uint8_t kind) { return Ready(slots, kind) >= 2; }

// Blood Tap is worth its minute while a blood rune it would bring back has this long to go
constexpr std::uint32_t TAP_GAIN_MS = 5000;

constexpr bool BloodCooling(Slots const& slots)
{
    for (Slot const& slot : slots)
        if (slot.kind == BLOOD && slot.cooldownMs >= TAP_GAIN_MS)
            return true;
    return false;
}
}  // namespace deathknight::RuneRules

#endif
