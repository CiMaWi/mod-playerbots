/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICFOLLOWERS_H
#define _PLAYERBOT_TACTICFOLLOWERS_H

#include "TacticIds.h"

// The live test of BotTactics::OnCheck (CS5 design 6.4): the check hook runs its one follower, the seen bars,
// only for a bot it can act for. Game-free; the tactic selftests' "followers" suite proves that the test admits every
// bot whose bars have something to do.
// counting: the harness counts the bot; memoryOpen: a later check must close its bars; probed: this check's context
constexpr bool TacticCheckLive(bool counting, bool memoryOpen, TacticContext probed)
{
    return counting || memoryOpen || probed == TacticContext::Arena || probed == TacticContext::Battleground;
}

#endif
