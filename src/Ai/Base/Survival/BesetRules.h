/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BESETRULES_H
#define PLAYERBOTS_BESETRULES_H

#include <cstdint>

// PvP survival (VR17): a bot that enemy players beat with weapons trades some of its damage for armor, and takes the
// damage back when they have left it. A change costs a global cooldown, so the state holds for a while.
namespace BesetRules
{
constexpr float BEGIN_HEALTH = 70.0f;
constexpr float BEGIN_LIVE_S = 12.0f;
constexpr float PHYSICAL_SHARE = 0.5f;    // armor answers blows, no spells
constexpr std::uint32_t QUIET_MS = 5000;  // nobody aimed at the bot for so long: over

struct Facts
{
    std::uint32_t enemies = 0;  // players who aim at the bot
    float physicalShare = 0.0f;
    float health = 100.0f;
    float liveS = 3600.0f;
    std::uint32_t quietMs = 3600000;  // since an enemy player aimed at it
};

constexpr bool Holds(bool now, Facts const& facts)
{
    if (now)
        return facts.quietMs < QUIET_MS;
    if (!facts.enemies || facts.physicalShare < PHYSICAL_SHARE)
        return false;
    return facts.enemies > 1 || facts.health < BEGIN_HEALTH || facts.liveS < BEGIN_LIVE_S;
}
}  // namespace BesetRules

#endif
