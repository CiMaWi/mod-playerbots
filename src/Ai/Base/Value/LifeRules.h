/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LIFERULES_H
#define PLAYERBOTS_LIFERULES_H

#include <cstdint>
#include <limits>

// How long a target still lives (class-combat-2 KD9): its health over the damage per second that reaches it. Pure, no
// game types: EstimatedLifeSeconds (EstimatedLifetimeValue.h) reads the facts, tests/life-rules-selftest.cpp proves it
namespace LifeRules
{
constexpr float PLAYER_DAMAGE_SHARE = 0.25f;   // [E] of the estimate, in a fight with players
constexpr float PACK_DAMAGE_SHARE = 0.5f;      // of the estimate, where a group fights two or more creatures
constexpr float LASTING_SPELL_SECONDS = 6.0f;  // a creature's life a lasting spell asks for (class-combat-3 KE.8)
constexpr float CURSE_OF_AGONY_SECONDS = 10.0f;

// `dps`: the estimate, for creatures made as if all of it hit this one. `grouped`: it counts somebody besides the bot.
// `creatures`: how many the bot's side fights. Against a player only the player share holds. No damage: no end
inline float Seconds(float health, float dps, bool againstPlayer, bool grouped, std::uint32_t creatures)
{
    if (dps <= 0.0f)
        return std::numeric_limits<float>::infinity();
    float share = 1.0f;
    if (againstPlayer)
        share = PLAYER_DAMAGE_SHARE;
    else if (grouped && creatures >= 2)
        share = PACK_DAMAGE_SHARE;
    return health / (dps * share);
}

// How long a pack lives under the whole group's damage: no pack share (class-combat-3 KE1b). No damage: no end
inline float PackSeconds(float health, float dps)
{
    return dps > 0.0f ? health / dps : std::numeric_limits<float>::infinity();
}

// A channelled area spell is worth it when the pack lives at least half its time; no channel (instants, ground casts)
// and a fight with players ask nothing
inline bool ChannelWorth(float packHealth, float dps, float channelSeconds, bool againstPlayer)
{
    return channelSeconds <= 0.0f || againstPlayer || PackSeconds(packHealth, dps) >= channelSeconds / 2.0f;
}

// Lava Burst: on the caster's Flame Shock; against a creature also while that shock cools or is refused for the short
// life left. Against a player only on the shock (KC.268)
inline bool LavaBurstUseful(bool shockOnTarget, bool againstPlayer, bool shockCooling, bool shockWorthCasting)
{
    return shockOnTarget || (!againstPlayer && (shockCooling || !shockWorthCasting));
}
}  // namespace LifeRules

#endif
