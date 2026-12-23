/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CASTPAYRULES_H
#define _PLAYERBOT_CASTPAYRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "CombatTallyState.h"

// The cast gate's rule (combat-foundation CF9, CF.77; INTERFACE §3.1): can the bot pay for this spell now. Pure: the
// caller (PlayerbotAI::CanCastSpell) reads the bot as the core's Spell::CheckItems, CheckPower and CheckRuneCost would
// at the cast, without a spell object. Invariant I-C1: a cast the gate passes is never refused by the core for power,
// runes, reagents or ammunition.
namespace CastPay
{
using CombatTally::Resource;

constexpr std::size_t RUNE_KINDS = 3;  // blood, frost, unholy: the core's RuneType below RUNE_DEATH
constexpr std::size_t RUNE_SLOTS = 6;  // MAX_RUNES
constexpr std::uint8_t DEATH_RUNE = 3;

struct Rune
{
    std::uint8_t type = 0;  // the core's RuneType: blood, frost, unholy or death
    bool ready = false;     // no cooldown left
};

// What the spell costs and what the bot holds
struct Cost
{
    bool cheatPower = false;  // `.cheat power`: no power or rune cost (CheckPower, CheckRuneCost)
    bool itemCast = false;    // cast from an item: it pays no power or runes (CheckPower)

    // the spell's power, Health for a spell paid with health; cost by SpellInfo::CalcPowerCost with the bot's
    // modifiers (Clearcasting included), current the bot's value of it in the core's units
    Resource power = Resource::Mana;
    std::int32_t cost = 0;
    std::uint32_t current = 0;
    // what the effect takes of the power beyond the cost (Execute), negative when it gives some back; no part of the
    // lack
    std::int32_t extra = 0;

    // a death knight's rune cost after modifiers (CheckRuneCost); runeCost false: none
    bool runeCost = false;
    std::array<std::int32_t, RUNE_KINDS> runes{};
    std::array<Rune, RUNE_SLOTS> slots{};

    // reagentFree: CanNoReagentCast (a glyph, an aura) or a cast item without reagent cost; reagentsHeld: every
    // reagent in its count (read only when not reagentFree)
    bool reagentFree = true;
    bool reagentsHeld = true;

    // the spell's weapon damage needs ammunition (or a thrown weapon) and the bot has none fitting
    bool needsAmmo = false;
    bool hasAmmo = true;
};

// Spell::CheckRuneCost's count: each ready rune pays one of its own kind, a death rune any; true when every rune is
// paid
constexpr bool RunesPaid(Cost const& c)
{
    std::array<std::int32_t, RUNE_KINDS + 1> need{c.runes[0], c.runes[1], c.runes[2],
                                                  static_cast<std::int32_t>(RUNE_SLOTS)};
    for (Rune const& rune : c.slots)
        if (rune.ready && rune.type <= DEATH_RUNE && need[rune.type] > 0)
            --need[rune.type];

    for (std::size_t i = 0; i < RUNE_KINDS; ++i)
        if (need[i] > 0)
            need[DEATH_RUNE] += need[i];

    return need[DEATH_RUNE] <= static_cast<std::int32_t>(RUNE_SLOTS);
}

// The first lack in the core's order (CheckItems: reagents, ammunition; then CheckPower: health, runes, power), or
// nothing when the bot can pay
constexpr std::optional<Resource> FirstLack(Cost const& c)
{
    if (!c.reagentFree && !c.reagentsHeld)
        return Resource::Reagent;
    if (c.needsAmmo && !c.hasAmmo)
        return Resource::Ammo;
    if (c.cheatPower || c.itemCast)
        return std::nullopt;

    if (c.power == Resource::Health)
    {
        if (c.cost > 0 && c.current <= static_cast<std::uint32_t>(c.cost))
            return Resource::Health;
        return std::nullopt;
    }

    if (c.runeCost && !RunesPaid(c))
        return Resource::Runes;
    if (c.cost > 0 && c.current < static_cast<std::uint32_t>(c.cost))
        return c.power;
    return std::nullopt;
}

// The refusal's word: reagents for a reagent or ammunition, power_gate for the rest
constexpr CombatTally::CastRefusal RefusalOf(Resource lack)
{
    return lack == Resource::Reagent || lack == Resource::Ammo ? CombatTally::CastRefusal::Reagents
                                                               : CombatTally::CastRefusal::PowerGate;
}

// The power gate's amount for a lack, in PowerPoints' units (mana and health in percent of max, rage and runic
// power in points, the core keeping tenths), rounded up so the gate stays unmet while the bot is short; a rune note
// is 1 (its evidence is recency alone)
constexpr std::uint32_t NotePoints(Resource lack, std::uint32_t cost, std::uint32_t max)
{
    constexpr std::uint32_t PERCENT = 100;
    constexpr std::uint32_t POINT_SCALE = 10;
    switch (lack)
    {
        case Resource::Mana:
        case Resource::Health:
            if (!max)
                return 1;
            return std::max<std::uint32_t>(1,
                                           static_cast<std::uint32_t>((std::uint64_t{cost} * PERCENT + max - 1) / max));
        case Resource::Rage:
        case Resource::RunicPower:
            return std::max<std::uint32_t>(1, (cost + POINT_SCALE - 1) / POINT_SCALE);
        case Resource::Runes:
            return 1;
        default:
            return std::max<std::uint32_t>(1, cost);
    }
}
}  // namespace CastPay

#endif
