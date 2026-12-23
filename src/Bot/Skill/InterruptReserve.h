/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_INTERRUPTRESERVE_H
#define PLAYERBOTS_INTERRUPTRESERVE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "CastPayRules.h"

// What a bot keeps back while its interrupt waits for the reaction alone (class-combat-2 KD17), for every class and
// resource. Pure: SkillMultiplier says whether an interrupt waits and reads both costs (CastCostOf).
// Invariant: a cast is held only if the bot can pay both spells now and could not pay the interrupt after the cast.
namespace InterruptReserve
{
// The interrupt's cost as the bot would face it after the other cast. Runes go as Spell::TakeRunePower takes them:
// the ready runes of the cost's own kinds first, death runes for the rest
constexpr CastPay::Cost After(CastPay::Cost interrupt, CastPay::Cost const& cast)
{
    if (cast.power == interrupt.power)
    {
        std::int64_t const spent = std::int64_t{std::max(cast.cost, 0)} + std::max(cast.extra, 0);
        interrupt.current = static_cast<std::uint32_t>(std::max<std::int64_t>(0, interrupt.current - spent));
    }

    if (!cast.runeCost)
        return interrupt;

    std::int32_t death = 0;
    for (std::size_t kind = 0; kind < CastPay::RUNE_KINDS; ++kind)
    {
        std::int32_t need = cast.runes[kind];
        for (CastPay::Rune& rune : interrupt.slots)
            if (need > 0 && rune.ready && rune.type == kind)
            {
                rune.ready = false;
                --need;
            }
        death += std::max(need, 0);
    }

    for (CastPay::Rune& rune : interrupt.slots)
        if (death > 0 && rune.ready && rune.type == CastPay::DEATH_RUNE)
        {
            rune.ready = false;
            --death;
        }

    return interrupt;
}

// The cast would take what the waiting interrupt needs. waits: the interrupt is due and its tool ready, only the
// reaction to the enemy's cast is missing. A cast the bot cannot pay is the cast gate's to refuse
constexpr bool Holds(bool waits, CastPay::Cost const& interrupt, CastPay::Cost const& cast)
{
    return waits && !CastPay::FirstLack(interrupt) && !CastPay::FirstLack(cast) &&
           CastPay::FirstLack(After(interrupt, cast)).has_value();
}
}  // namespace InterruptReserve

#endif
