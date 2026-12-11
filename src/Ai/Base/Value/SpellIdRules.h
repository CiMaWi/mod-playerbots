/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SPELLIDRULES_H
#define _PLAYERBOT_SPELLIDRULES_H

#include <cstdint>

// The `spell id` value's rules (combat-foundation CF9b, CF.22): which entries of the bot's spell map count as known,
// and which of the spells of one name wins. Pure: SpellIdValue.cpp reads the PlayerSpell and SpellInfo fields.
namespace SpellIdRules
{
// An entry the bot can cast now: not removed, the active rank of its chain, and in the active talent spec (a talent
// of the other spec, or one a reset left in the map with specMask 0, is refused by Player::HasSpell)
constexpr bool Usable(bool removed, bool active, std::uint8_t specMask, std::uint8_t activeSpec)
{
    return !removed && active && activeSpec < 8 && (specMask & (1u << activeSpec)) != 0;
}

// A name can match a rank chain and unrelated chainless spells (a profession recipe of the same name, upstream #3063).
// Always prefer the chained spell, then the higher rank.
constexpr bool IsBetterRank(bool candidateRanked, std::uint8_t candidateRank, bool bestRanked, std::uint8_t bestRank)
{
    if (candidateRanked != bestRanked)
        return candidateRanked;

    return candidateRank > bestRank;
}
}  // namespace SpellIdRules

#endif
