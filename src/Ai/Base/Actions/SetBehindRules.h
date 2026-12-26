/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SETBEHINDRULES_H
#define _PLAYERBOT_SETBEHINDRULES_H

// When a melee bot can step behind its target (awareness-5 AX5): the one rule of the trigger "can go behind target"
// and of the action "set behind". Pure, so tests/set-behind-selftest.cpp proves it without the server.

#include <cmath>
#include <numbers>

namespace SetBehindRules
{
// facing: the target's orientation less the direction from it to the bot, 0..2pi; within a right angle of 0 the bot
// is not behind it yet
inline bool CanGoBehind(bool targetAfterBot, bool inMeleeRange, bool targetMoving, float facing)
{
    float const pi = std::numbers::pi_v<float>;
    float const delta = facing > pi ? facing - 2.0f * pi : facing;
    return !targetAfterBot && inMeleeRange && !targetMoving && std::fabs(delta) <= pi / 2.0f;
}
}  // namespace SetBehindRules

#endif
