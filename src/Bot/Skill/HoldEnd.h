/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HOLDEND_H
#define PLAYERBOTS_HOLDEND_H

#include <algorithm>
#include <cmath>

#include "Pace.h"
#include "Reaction.h"

// The first press after a hold (a loss of control; for who casts a silence too), in arenas. A player sees the end
// coming or is surprised by it, and in neither case presses in the very moment the hold ends. So the hands wait once:
// - an end foreseen (the hold ran out): the reaction ran during the hold, so the bot needs about the shortest time a
//   human's answer takes, never less, and more by the spread its reactions have;
// - an end by surprise (dispelled, broken by damage): its ordinary reaction;
// - a hold the bot broke itself: no wait, it chose the moment.
// Only presses wait (Pace.h holds them, and its timer names the moment); the bot walks and turns at once. Pure, as
// Reaction.h and Pace.h; BotSkill::NoteAuraEnd and NoteOwnCast feed it.
namespace HoldEnd
{
enum class Kind : uint8
{
    None = 0,  // no hold of a bot this rule is for
    Foreseen,
    Surprise
};

struct Facts
{
    bool Arena = false;
    bool Held = false;       // the aura that ended held the bot
    bool StillHeld = false;  // and another one still does
    bool Expired = false;    // it ran out
};

inline Kind KindOf(Facts const& facts)
{
    if (!facts.Arena || !facts.Held || facts.StillHeld)
        return Kind::None;

    return facts.Expired ? Kind::Foreseen : Kind::Surprise;
}

// From the end to the first press, the same whenever it is asked. key: the aura that ended, StartMs its end
inline uint32 WaitMs(SkillReaction::Bot const& bot, ReactionParams const& params, SkillReaction::Key const& key,
                     Kind kind)
{
    if (kind == Kind::None)
        return 0;

    if (kind == Kind::Surprise)
        return SkillReaction::TransitMs(params) + SkillReaction::DrawMs(bot, params, key);

    // The bot's own spread round the shortest time, the sooner half turned over to the later side
    SkillReaction::Bot ready = bot;
    ready.State.Mu = std::log(static_cast<float>(params.MinMs));
    float const shortest = static_cast<float>(params.MinMs);
    float const drawn = static_cast<float>(ReactionMs(ready.State, 1, SkillReaction::KeyHash(ready, key)));
    float const waits = drawn < shortest ? shortest * shortest / drawn : drawn;
    return SkillReaction::TransitMs(params) + static_cast<uint32>(waits + 0.5f);
}

// The hold ended at nowMs. update: the server update it ended in, any number that is another one in the next
inline void Ended(Pace::State& state, Kind kind, uint32 waitMs, uint32 nowMs, uint32 update)
{
    if (kind == Kind::None)
        return;

    state.ReadyMs = std::max(1u, nowMs + waitMs);
    state.ReadyUpdate = kind == Kind::Surprise ? update : 0;
}

// The bot has cast something of its own will. Held it can cast only what frees it, and the hold ends within that cast:
// so an end by surprise of the same update was its own doing
inline void OwnCast(Pace::State& state, uint32 update)
{
    if (state.ReadyUpdate && state.ReadyUpdate == update)
        state.ReadyMs = 0;
}
}  // namespace HoldEnd

#endif
