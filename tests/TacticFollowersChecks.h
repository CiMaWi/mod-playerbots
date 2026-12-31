/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICFOLLOWERSCHECKS_H
#define _PLAYERBOT_TACTICFOLLOWERSCHECKS_H

#include "TacticFollowers.h"

// CS5 design 6.4: the check hook's live test admits a bot whenever the opponent memory's own guard can pass, and no bot
// it has nothing to do for. ObserveOpponents opens or closes the memory against the running match: an open memory or a
// probe of a match. check(ok, what) as TacticChecks.h's TacticCheck.
template <typename Check>
void RunFollowerChecks(Check const& check)
{
    for (uint32 index = 0; index < TACTIC_CONTEXT_COUNT; ++index)
    {
        auto const probed = static_cast<TacticContext>(index);
        bool const match = probed == TacticContext::Arena || probed == TacticContext::Battleground;
        check(TacticCheckLive(false, false, probed) == match, "a bot is live in a match alone");
        check(TacticCheckLive(false, true, probed), "a bot whose memory is open is live until a check closes it");
        check(TacticCheckLive(true, false, probed), "a bot the harness counts is live");
    }
}

#endif
