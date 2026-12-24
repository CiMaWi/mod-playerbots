/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OPENEDONRULES_H
#define _PLAYERBOT_OPENEDONRULES_H

#include <algorithm>
#include <cstdint>

#include "HinderRules.h"

// The moment a bot is opened on (open-world fights VW12): an enemy player attacks a bot that was in no fight with
// players and had not picked him. For a few seconds the first answer goes before the damage. Player-free for the
// selftest (tests/opened-on-rules-selftest.cpp)
namespace OpenedOnRules
{
constexpr std::uint32_t PHASE_MS = 3000;
// The attacker may show later than the fight itself (a reference comes before his target is seen): so long is he
// looked for
constexpr std::uint32_t LOOK_MS = 1000;

enum class Phase : std::uint8_t
{
    None,    // no fight with players, or one the bot began
    Looks,   // a fight began, its opener is not seen yet
    Opened,  // the moment itself
    Past     // over, until the fight ends
};

// What the first answer is for: away from him, or up to him
enum class Aim : std::uint8_t
{
    None,
    Break,
    Make
};

struct State
{
    Phase phase = Phase::None;
    std::uint32_t sinceMs = 0;  // of the fight while it looks, of the moment after
    std::uint64_t by = 0;
    float healthPct = 0.0f;  // the bot's at the beginning
    Aim aim = Aim::None;
};

// The enemy seen attacking the bot now; `picked`: the bot had chosen or attacked him itself
struct Opener
{
    std::uint64_t guid = 0;
    bool picked = false;
    Aim aim = Aim::None;
};

enum class Edge : std::uint8_t
{
    None,
    Begins,
    Ends
};

// One update. `fights`: in a fight with players; `opener`: guid 0 when nobody is seen attacking; `there`: the one who
// opened can still be answered
constexpr Edge Update(State& state, bool fights, Opener const& opener, bool there, float healthPct, std::uint32_t nowMs)
{
    if (!fights)
    {
        bool const open = state.phase == Phase::Opened;
        state.phase = Phase::None;
        return open ? Edge::Ends : Edge::None;
    }
    if (state.phase == Phase::None)
    {
        state = State();
        state.phase = Phase::Looks;
        state.sinceMs = nowMs;
    }
    if (state.phase == Phase::Looks)
    {
        if (opener.guid && !opener.picked)
        {
            state.phase = Phase::Opened;
            state.sinceMs = nowMs;
            state.by = opener.guid;
            state.healthPct = healthPct;
            state.aim = opener.aim;
            return Edge::Begins;
        }
        if (opener.guid || nowMs - state.sinceMs >= LOOK_MS)
            state.phase = Phase::Past;
        return Edge::None;
    }
    if (state.phase == Phase::Opened && (!there || nowMs - state.sinceMs >= PHASE_MS))
    {
        state.phase = Phase::Past;
        return Edge::Ends;
    }
    return Edge::None;
}

// The first answer was pressed: the moment is over. True when it was open
constexpr bool Answered(State& state)
{
    if (state.phase != Phase::Opened)
        return false;
    state.phase = Phase::Past;
    return true;
}

// The health lost since the moment began, 0 before
constexpr float Lost(State const& state, float healthPct)
{
    return state.phase == Phase::Opened || state.phase == Phase::Past ? std::max(0.0f, state.healthPct - healthPct)
                                                                      : 0.0f;
}

// By the way the two hurt: who fights from a distance wants away from who fights at hand, and the other way round.
// Between two of a kind neither gains by it
constexpr Aim AimOf(HinderRules::Pursuer own, HinderRules::Pursuer opener)
{
    bool const ownAtHand = own == HinderRules::Pursuer::Contact;
    bool const openerAtHand = opener == HinderRules::Pursuer::Contact;
    if (ownAtHand == openerAtHand)
        return Aim::None;
    return ownAtHand ? Aim::Make : Aim::Break;
}
}  // namespace OpenedOnRules

#endif
