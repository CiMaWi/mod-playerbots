/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTMOTIONHOLD_H
#define _PLAYERBOT_BOTMOTIONHOLD_H

#include <cstdint>

#include "MovementPriority.h"

// Apart from its rules (BotMotionRules.h), since every action's header holds one (LastMovementValue.h)
namespace BotMotionRules
{
// A wait that an action asked for; ms 0: none
struct Hold
{
    std::uint32_t atMs = 0;
    std::uint32_t ms = 0;
    MovementPriority priority = MovementPriority::MOVEMENT_IDLE;
};
}  // namespace BotMotionRules

#endif
