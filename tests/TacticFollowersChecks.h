/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICFOLLOWERSCHECKS_H
#define _PLAYERBOT_TACTICFOLLOWERSCHECKS_H

#include <format>
#include <string>

#include "TacticFollowers.h"

// CS5 design 6.4: the check hook's live test admits a follower whenever that follower's own guard can pass, for every
// combination of the switch, scopes, masks and contexts. The guards are stated here apart from the table, as OnCheck's
// callees read them at their entry. check(ok, what) as TacticChecks.h's TacticCheck.
template <typename Check>
void RunFollowerChecks(Check const& check)
{
    uint32 const contexts = TACTIC_CONTEXT_COUNT;
    std::string firstUnsound;
    std::string firstInexact;
    uint32 cases = 0;
    for (bool const trackEnable : {false, true})
    {
        for (uint32 scopeBits = 0; scopeBits <= TACTIC_SCOPE_ALL; ++scopeBits)
        {
            uint8 const scope = static_cast<uint8>(scopeBits);
            TacticFollowerTable const table = BuildTacticFollowerTable(trackEnable, scope);
            for (uint32 context = 0; context < contexts; ++context)
            {
                bool const expected = trackEnable && ScopeAllows(scope, static_cast<TacticContext>(context));
                if (expected != table[context] && firstInexact.empty())
                    firstInexact = std::format("track {} scope {} context {}", trackEnable, scopeBits, context);
            }

            // The follower's tactic and Fake, which no follower reads
            for (uint32 maskBits = 0; maskBits < 4; ++maskBits)
            {
                uint32 const mask = ((maskBits & 1) ? TacticBit(TacticId::Natural) : 0) |
                                    ((maskBits & 2) ? TacticBit(TacticId::Fake) : 0);
                for (uint32 caseBits = 0; caseBits < 4 * contexts * contexts; ++caseBits)
                {
                    bool const memoryOpen = (caseBits & 2) != 0;
                    TacticCheckInputs inputs;
                    inputs.Counting = (caseBits & 1) != 0;
                    inputs.Leftover = memoryOpen;
                    inputs.Mask = mask;
                    inputs.Stored = static_cast<TacticContext>((caseBits >> 2) % contexts);
                    inputs.Probed = static_cast<TacticContext>((caseBits >> 2) / contexts);
                    // ObserveOpponents opens or closes the memory against the running match: an open memory or a
                    // probe of a match
                    bool const observe = memoryOpen || inputs.Probed == TacticContext::Arena ||
                                         inputs.Probed == TacticContext::Battleground;
                    bool const natural = trackEnable && IsTacticAllowed(mask, TacticId::Natural, scope, inputs.Stored);
                    ++cases;
                    if ((observe || natural) && !TacticCheckLive(table, inputs) && firstUnsound.empty())
                        firstUnsound = std::format("track {} scope {} mask {} case {}", trackEnable, scopeBits,
                                                   maskBits, caseBits);
                }
            }
        }
    }

    check(firstInexact.empty(), "the follower table is the follower's guard per context " + firstInexact);
    check(firstUnsound.empty(), "the live test admits every follower whose guard passes " + firstUnsound);
    check(cases == 2 * (TACTIC_SCOPE_ALL + 1u) * 4 * 4 * contexts * contexts, "the follower cases ran in full");

    // Main's switches (tactics off, memory on): a bot outside a match is not live, one in a battleground is
    TacticFollowerTable const offTable{};
    TacticCheckInputs plain;
    plain.Mask = TACTIC_ALL_MASK;
    check(!TacticCheckLive(offTable, plain), "tactics off, memory on: a bot in PvE is not live");
    plain.Probed = TacticContext::Battleground;
    check(TacticCheckLive(offTable, plain), "tactics off, memory on: a bot in a battleground is live");
    plain.Probed = TacticContext::OpenWorldPvp;
    check(!TacticCheckLive(offTable, plain), "tactics off, memory on: open-world PvP is not live");
}

#endif
