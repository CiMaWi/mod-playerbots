/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STEERINGRAW_H
#define _PLAYERBOT_STEERINGRAW_H

#include <cstdint>

// The kinds of the AI's own movement orders, alone so that each movement action can name its own (MovementActions.h)
namespace Steering
{
// A raw order of the bot's AI: a walk or a stop changes its motion; a turn in place launches a spline of its own, which
// ends a move under way, so it counts as an order only while the bot moves
enum class Raw : std::uint8_t
{
    Move,   // a stop, or a move no action's WalkKind names
    Turn,   // a turn in place
    Own,    // a walk of the AI's own for the fight: a stance goes on and waits for it
    Order,  // a walk a person, an objective or a task wants: it ends the stance (positioning INTERFACE.md §1.8)
    Count
};
}  // namespace Steering

#endif
