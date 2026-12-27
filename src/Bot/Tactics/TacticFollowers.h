/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICFOLLOWERS_H
#define _PLAYERBOT_TACTICFOLLOWERS_H

#include <array>

#include "Define.h"
#include "TacticIds.h"

// The live test of BotTactics::OnCheck (CS5 design 6.4): the check hook runs its followers only for a bot one of
// them can act for. Game-free; the tactic selftests' "followers" suite proves that the test admits every follower
// whose own guard can pass.

// One entry per TacticContext: the tactic-keyed follower of OnCheck, FeedNaturalTrack, can pass its guard in that
// (stored) context. The opponent memory has no tactic bit: MemoryIn below
using TacticFollowerTable = std::array<bool, TACTIC_CONTEXT_COUNT>;

// trackEnable: Playerbots.Natural.Track.Enable; scope: the Natural tactic's (config load and reload)
constexpr TacticFollowerTable BuildTacticFollowerTable(bool trackEnable, uint8 scope)
{
    TacticFollowerTable table{};
    for (uint32 context = 0; context < TACTIC_CONTEXT_COUNT; ++context)
        table[context] = trackEnable && ScopeAllows(scope, static_cast<TacticContext>(context));

    return table;
}

struct TacticCheckInputs
{
    bool Counting = false;                      // the harness counts the bot (pvpTestCounting)
    bool Leftover = false;                      // a follower left state a later check must close (an open memory)
    uint32 Mask = 0;                            // the bot's tactic mask
    TacticContext Stored = TacticContext::Pve;  // the context the guards read (the last check's store)
    TacticContext Probed = TacticContext::Pve;  // this check's probe
};

// live = counting || leftover || (FollowersFor[stored] and the Natural bit) || MemoryIn[probed]
constexpr bool TacticCheckLive(TacticFollowerTable const& table, TacticCheckInputs const& inputs)
{
    bool const memoryIn = inputs.Probed == TacticContext::Arena || inputs.Probed == TacticContext::Battleground;
    return inputs.Counting || inputs.Leftover ||
           (table[static_cast<uint32>(inputs.Stored)] && (inputs.Mask & TacticBit(TacticId::Natural)) != 0) || memoryIn;
}

#endif
