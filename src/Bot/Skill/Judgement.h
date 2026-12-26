/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_JUDGEMENT_H
#define _PLAYERBOT_JUDGEMENT_H

#include <algorithm>

#include "NaturalReaction.h"

// How far a bot misjudges what a choice is worth (skill-reaction VS20). The choice itself is computed in full; the
// error lies on the worth of each object. So a clear best stays the best, a close call goes wrong often, and what the
// bot does instead is the second best, never nonsense. The draw is a bell, the bot's own for each object and kind, and
// stays for a while: an opinion, not a flicker.
//
// Pure: no state, no clock. nowMs is a getMSTime() stamp; where it wraps an opinion changes early, once in 49 days
namespace Judgement
{
enum class Kind : uint8
{
    Enemy,  // which enemy player to fight (TargetRules.h), in points of its score
    Reach   // how near an enemy player is for a big cooldown (CooldownRules.h), in seconds of running
};

// Measured in 5v5 (vs20-judge-5v5): a spread of 30 cost a side of skill 20 about 7 points of win share, made its
// dealers agree on an enemy in 51 % instead of 78 % of the time and widened 80 against 20 by 5 points. Half of it is
// plenty to be seen
constexpr float ENEMY_SPREAD = 15.0f;
// [E] A big cooldown nearly always waits some seconds for the enemy to be near. Who misjudges the way by this much
// starts it while it still runs there, or a little late
constexpr float REACH_SPREAD = 2.0f;
// Up to this Wisdom the whole spread, from there on a straight line to none at 99
constexpr uint8 WHOLE_UP_TO = 20;
constexpr uint8 NONE_AT = 99;
constexpr uint32 OPINION_MS = 12000;
constexpr double WIDEST = 2.5;  // in sigmas

constexpr uint64 SALT = 0x510E527FADE682D1ULL;

// Wisdom 0 is full ability: no error
constexpr float SpreadOf(Kind kind, uint8 wisdom)
{
    float const whole = kind == Kind::Reach ? REACH_SPREAD : ENEMY_SPREAD;
    if (wisdom == 0 || wisdom >= NONE_AT)
        return 0.0f;
    if (wisdom <= WHOLE_UP_TO)
        return whole;
    return whole * static_cast<float>(NONE_AT - wisdom) / static_cast<float>(NONE_AT - WHOLE_UP_TO);
}

// What the bot adds to the object's worth. Every bot changes its mind at its own moments
inline float ErrorOf(uint64 bot, uint64 object, Kind kind, float spread, uint32 nowMs)
{
    if (spread <= 0.0f)
        return 0.0f;
    uint64 const own = SplitMix64(bot ^ SALT);
    uint64 const slice = (nowMs + own % OPINION_MS) / OPINION_MS;
    uint64 const hash = SplitMix64(SplitMix64(own ^ object) ^ (static_cast<uint64>(kind) << 56) ^ slice);
    return spread * static_cast<float>(std::clamp(Probit(UnitFromHash(hash)), -WIDEST, WIDEST));
}
}  // namespace Judgement

#endif
