/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_OWNCASTANSWER_H
#define PLAYERBOTS_OWNCASTANSWER_H

#include <cstdint>

// When the bot's cast in progress already is a cast reaction's answer (class-combat KC11f). The reaction engine drops
// such a row instead of breaking the cast to start the same spell again (a Howl of Terror cast with a cast time broke
// itself every 30 ms). Kept apart from CastBreakRules.h, which a widely included header carries
namespace CastBreak
{
// The cast in progress answers the row when it is the same spell (first ranks of the chains, so another rank counts)
// and either needs no unit target (an area at the caster: Howl of Terror) or is cast at the row's own unit. A cast of
// the same spell at another unit, or at a unit the row no longer names, still yields: a paladin's Holy Light on a party
// member breaks for its own Defensive Holy Light
constexpr bool OwnCastAnswers(std::uint32_t ownFirstInChain, std::uint32_t askFirstInChain, bool ownNeedsUnitTarget,
                              bool ownAtRowUnit)
{
    return ownFirstInChain && ownFirstInChain == askFirstInChain && (!ownNeedsUnitTarget || ownAtRowUnit);
}
}  // namespace CastBreak

#endif
