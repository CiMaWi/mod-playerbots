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

// What a death knight's row may ask of the runes (class combat KC20c-1, KC.252). The cast gate already counts the ready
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

// Empower Rune Weapon brings back all six runes: worth it while none is ready or comes back this soon (KC.256)
constexpr std::uint32_t EMPOWER_WAIT_MS = 3000;

constexpr bool NoneSoon(Slots const& slots)
{
    for (Slot const& slot : slots)
        if (slot.cooldownMs <= EMPOWER_WAIT_MS)
            return false;
    return true;
}

// Runic power is saved for Summon Gargoyle (60) from shortly before it is ready, up to where Death Coil (40) leaves
// enough to have it back in time (KC.256)
constexpr std::uint32_t GARGOYLE_BEFORE_MS = 5000;
constexpr std::uint32_t GARGOYLE_SAVED = 80;

constexpr bool SavesForGargoyle(std::uint32_t cooldownLeftMs, std::uint32_t runicPower)
{
    return cooldownLeftMs <= GARGOYLE_BEFORE_MS && runicPower < GARGOYLE_SAVED;
}

// The hold for Death and Decay (KC.257). In a pack the other rows leave their runes from shortly before the spell is
// ready until it is cast, but not longer than a few seconds after: the area rule may refuse it (a crowd-controlled or
// an idle creature stands in it). The moment it came ready is kept from the last look at its cooldown
struct DecayHold
{
    static constexpr std::size_t PACK = 3;  // the count of the Death and Decay row
    static constexpr std::int32_t BEFORE_MS = 2000;
    static constexpr std::int32_t AFTER_MS = 4000;

    constexpr bool Holds(std::uint32_t cooldownLeftMs, std::uint32_t nowMs, std::size_t enemies)
    {
        if (cooldownLeftMs)
        {
            readyAtMs = nowMs + cooldownLeftMs;
            seen = true;
        }
        if (!seen || enemies < PACK)
            return false;
        std::int32_t const sinceReady = static_cast<std::int32_t>(nowMs - readyAtMs);
        // a hold that is over stays over until the next cast
        if (sinceReady > AFTER_MS)
            seen = false;
        return sinceReady >= -BEFORE_MS && sinceReady <= AFTER_MS;
    }

    std::uint32_t readyAtMs = 0;
    bool seen = false;
};
}  // namespace deathknight::RuneRules

#endif
