/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CANDIDATERULES_H
#define PLAYERBOTS_CANDIDATERULES_H

#include <cstdint>

// The one order in which the combat engine and the reaction engine try a popped action. Each loop answers the
// questions its own way (its multipliers, what a held or impossible one gets, the offsets of its follow-up pushes)
namespace CandidateRules
{
enum class Outcome : std::uint8_t
{
    Useless,
    Held,           // the pace steps it back; `held` has dealt with the node
    Impossible,     // or vetoed: the caller pushes the alternatives
    Deferred,       // queued again behind a held one; `deferred` has done it
    Prerequisites,  // they go first; `prerequisites` has pushed them and the action again
    Ready           // the caller runs it
};

// useful, held, possible, deferred, prerequisites answer bool; weigh returns the relevance after the multipliers.
// relevance: the basket's on entry, the weighed one afterwards
template <class Useful, class Weigh, class Held, class Possible, class Deferred, class Prerequisites>
Outcome Try(float& relevance, Useful&& useful, Weigh&& weigh, Held&& held, Possible&& possible, Deferred&& deferred,
            Prerequisites&& prerequisites)
{
    if (!useful())
        return Outcome::Useless;

    relevance = weigh();
    if (relevance > 0.0f && held())
        return Outcome::Held;

    // possible is asked before the veto's answer is read: the loop decides what a vetoed one costs
    bool const can = possible();
    if (!can || relevance <= 0.0f)
        return Outcome::Impossible;

    if (deferred())
        return Outcome::Deferred;

    return prerequisites() ? Outcome::Prerequisites : Outcome::Ready;
}
}  // namespace CandidateRules

#endif
