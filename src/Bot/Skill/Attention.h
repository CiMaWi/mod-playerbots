/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ATTENTION_H
#define _PLAYERBOT_ATTENTION_H

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "NaturalReaction.h"

// Whom a bot follows (skill-reaction VS17). A player follows a few others at once and glances at the rest: what happens
// to someone it does not follow it learns at its next look around. The bot itself, its target and who attacks it are
// always followed (BotSkill::NoticedMs asks for them); beyond those the few chosen here, anew at each look.
//
// The moments of the looks are the bot's own and follow from the clock alone, so everything that asks gets the same
// ones. Pure: no game types, no clock. nowMs is a getMSTime() stamp; where it wraps a look comes early, once in 49 days
namespace Attention
{
// About four things can be followed at once, two more by who is trained in it; [E] how the target and the attackers
// count in, and how often the rest is looked at
constexpr float FOLLOWS_AT_1 = 2.0f;
constexpr float FOLLOWS_AT_99 = 6.0f;
constexpr float LOOK_EVERY_MS_AT_1 = 5000.0f;
constexpr float LOOK_EVERY_MS_AT_99 = 1200.0f;
constexpr std::size_t MOST = 6;
// Yards by which one is ahead of the others: whom the bot follows already, and the side its role looks to first
constexpr float FOLLOWED_AHEAD_YARDS = 8.0f;
constexpr float SIDE_AHEAD_YARDS = 15.0f;

constexpr uint64 SALT = 0x3C6EF372FE94F82BULL;

struct Mind
{
    uint8 Follows = 0;
    uint32 LookEveryMs = 0;  // 0: full ability, nothing escapes it
};

struct Followed
{
    uint64 Unit = 0;
    uint32 SinceMs = 0;
};

struct State
{
    uint64 Own = 0;  // the bot's own hash
    Mind Of;
    std::array<Followed, MOST> List{};
    uint8 Count = 0;
    bool Chosen = false;
    uint32 ChosenMs = 0;  // the look they were chosen at
};

// A player the bot could follow
struct Candidate
{
    uint64 Unit = 0;
    float Yards = 0.0f;
    bool Friend = false;
};

// By the bot's Focus, 0 = full ability
inline Mind ComputeMind(uint8 focus, float exponent)
{
    if (focus == 0)
        return {};

    float const position = SkillPosition(focus);
    return {static_cast<uint8>(std::lround(SkillLerp(FOLLOWS_AT_1, FOLLOWS_AT_99, position, exponent))),
            static_cast<uint32>(std::lround(SkillLerp(LOOK_EVERY_MS_AT_1, LOOK_EVERY_MS_AT_99, position, exponent)))};
}

inline State Begin(uint64 bot, Mind mind)
{
    State state;
    state.Own = SplitMix64(bot ^ SALT);
    state.Of = mind;
    return state;
}

// The one look within the stretch of time that nowMs lies in: in its middle half, so two looks are a half to one and a
// half stretches apart
inline uint32 LookIn(State const& state, uint64 stretch)
{
    uint32 const every = state.Of.LookEveryMs;
    uint64 const inside = every / 4 + SplitMix64(state.Own ^ stretch) % std::max<uint32>(every / 2, 1);
    return static_cast<uint32>(stretch * every + inside - state.Own % every);
}

inline uint64 StretchOf(State const& state, uint32 nowMs)
{
    return (nowMs + state.Own % state.Of.LookEveryMs) / state.Of.LookEveryMs;
}

// The first look at or after atMs
inline uint32 NextLook(State const& state, uint32 atMs)
{
    uint64 const stretch = StretchOf(state, atMs);
    uint32 const look = LookIn(state, stretch);
    return static_cast<int32>(look - atMs) >= 0 ? look : LookIn(state, stretch + 1);
}

// The latest look at or before nowMs
inline uint32 LastLook(State const& state, uint32 nowMs)
{
    uint64 const stretch = StretchOf(state, nowMs);
    uint32 const look = LookIn(state, stretch);
    return static_cast<int32>(nowMs - look) >= 0 || stretch == 0 ? look : LookIn(state, stretch - 1);
}

// The bot has looked around since it last chose whom to follow
inline bool HasToChoose(State const& state, uint32 nowMs)
{
    return state.Of.LookEveryMs != 0 && (!state.Chosen || state.ChosenMs != LastLook(state, nowMs));
}

inline Followed const* Find(State const& state, uint64 unit)
{
    for (uint8 i = 0; i < state.Count; ++i)
        if (state.List[i].Unit == unit)
            return &state.List[i];

    return nullptr;
}

// Whom the bot follows from its last look on: the nearest, those it follows already a little ahead, and the friends or
// the enemies first by its role. Who is chosen anew has been followed since that look. Reorders the candidates
inline void Choose(State& state, std::span<Candidate> candidates, bool friendsFirst, uint32 nowMs)
{
    uint32 const lookMs = LastLook(state, nowMs);
    auto const distance = [&](Candidate const& candidate)
    {
        return candidate.Yards - (Find(state, candidate.Unit) ? FOLLOWED_AHEAD_YARDS : 0.0f) -
               (candidate.Friend == friendsFirst ? SIDE_AHEAD_YARDS : 0.0f);
    };
    std::size_t const count = std::min<std::size_t>(candidates.size(), state.Of.Follows);
    std::partial_sort(candidates.begin(), candidates.begin() + count, candidates.end(),
                      [&](Candidate const& a, Candidate const& b)
                      {
                          float const first = distance(a);
                          float const second = distance(b);
                          return first != second ? first < second : a.Unit < b.Unit;
                      });

    std::array<Followed, MOST> list{};
    for (std::size_t i = 0; i < count; ++i)
    {
        Followed const* const already = Find(state, candidates[i].Unit);
        list[i] = already ? *already : Followed{candidates[i].Unit, lookMs};
    }

    state.List = list;
    state.Count = static_cast<uint8>(count);
    state.Chosen = true;
    state.ChosenMs = lookMs;
}

// When the bot notices what began at startMs with this player, one that is not always followed: at once (0) if it
// followed him then, else at its next look, or at the one since which it follows him
inline uint32 NoticedMs(State const& state, uint64 unit, uint32 startMs)
{
    if (state.Of.LookEveryMs == 0)
        return 0;

    Followed const* const followed = Find(state, unit);
    if (followed && static_cast<int32>(startMs - followed->SinceMs) >= 0)
        return 0;

    return std::max(NextLook(state, startMs), 1u);
}
}  // namespace Attention

#endif
