/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LASTORDERRULES_H
#define _PLAYERBOT_LASTORDERRULES_H

#include "WalkRules.h"

namespace WalkRules
{
// The bot's last order as a walk's: an action's, or a glide that a dungeon run's driver or a ride launches itself. The
// orders of the layer, the engine and the tests are no walk's. Proven by tests/walk-rules-selftest.cpp
inline Order LastOrder(BotMotionRules::MoveRecord const& record)
{
    BotMotionRules::Owner const owner = record.asked.owner;
    if (owner != BotMotionRules::Owner::Action && owner != BotMotionRules::Owner::Glide)
        return {};
    return {record.launch, record.asked.target};
}

// The unit the bot walks after: the one the core's follow or chase goes to (`followed`, 0: none), else the one whose
// trail its order walks up
inline std::uint64_t WalksAfter(std::uint64_t followed, BotMotionRules::Moves const& now)
{
    if (followed || Wrong(Mutant::TrailIsNobodys))
        return followed;
    return now.runs && now.own ? now.record.asked.after : 0;
}
}  // namespace WalkRules

#endif
