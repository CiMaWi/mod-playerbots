/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TEAMWORDSRULES_H
#define PLAYERBOTS_TEAMWORDSRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// Arena team play (VA10): when a bot tells a person in its team what the team is after, free of core objects so
// tests/team-words-selftest.cpp proves it. One short line for each new goal, never two close together, and a goal
// that was told is not told again while it is the same. Each bot notes what it said itself and reads its mates' notes.
namespace TeamWordsRules
{
constexpr std::uint32_t APART_MS = 10000;  // between two lines of a team
constexpr std::uint32_t AGAIN_MS = 30000;  // the same goal told once more: by then it is a new one [E]
constexpr std::uint32_t FRESH_MS = 3000;   // an older goal is no news [E]
constexpr std::uint32_t STEADY_MS = 1500;  // a target the team keeps so long is its target [E]

enum class Kind : std::uint8_t
{
    None,
    Push,   // an enemy is about to fall
    Hold,   // one of ours is
    Target  // the team fights another enemy now
};

struct Goal
{
    Kind kind = Kind::None;
    std::uint64_t unit = 0;

    bool operator==(Goal const&) const = default;
};

// A goal and since when the bot has seen it
struct Since
{
    Goal goal;
    std::uint32_t sinceMs = 0;

    void See(Goal const& now, std::uint32_t nowMs)
    {
        if (now == goal)
            return;
        goal = now;
        sinceMs = nowMs;
    }
};

struct Line
{
    Goal goal;
    std::uint32_t saidMs = 0;
};

// What one bot said and sees. More lines than these do not fit into AGAIN_MS
struct Notes
{
    std::array<Line, AGAIN_MS / APART_MS + 1> said{};
    std::size_t next = 0;
    Since phase;   // Push, Hold or None
    Since target;  // Target or None

    void Say(Goal const& goal, std::uint32_t nowMs)
    {
        said[next] = Line{goal, nowMs};
        next = (next + 1) % said.size();
    }

    // Whether these lines leave room for one about the goal
    bool Allow(Goal const& goal, std::uint32_t nowMs) const
    {
        return std::none_of(said.begin(), said.end(),
                            [&goal, nowMs](Line const& line)
                            {
                                if (line.goal.kind == Kind::None)
                                    return false;
                                std::uint32_t const ago = nowMs - line.saidMs;
                                return ago < APART_MS || (line.goal == goal && ago < AGAIN_MS);
                            });
    }

    // The goal that is news now and that the team's lines leave room for (`room`); a danger to one of ours and a push
    // come before a change of target
    template <typename Room>
    Goal News(std::uint32_t nowMs, Room const& room) const
    {
        if (phase.goal.kind != Kind::None && nowMs - phase.sinceMs < FRESH_MS && room(phase.goal))
            return phase.goal;
        std::uint32_t const keptMs = nowMs - target.sinceMs;
        if (target.goal.kind != Kind::None && keptMs >= STEADY_MS && keptMs < STEADY_MS + FRESH_MS && room(target.goal))
            return target.goal;
        return {};
    }
};

// The enemy most of the team's fighters are after, of equals always the same one; 0: none. `after`: whom each fighter
// fights, 0 for none
template <std::size_t N>
constexpr std::uint64_t TeamTarget(std::array<std::uint64_t, N> const& after, std::size_t count)
{
    std::uint64_t best = 0;
    std::size_t most = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!after[i])
            continue;
        std::size_t with = 0;
        for (std::size_t k = 0; k < count; ++k)
            with += after[k] == after[i] ? 1 : 0;
        if (with > most || (with == most && after[i] < best))
        {
            best = after[i];
            most = with;
        }
    }
    return best;
}
}  // namespace TeamWordsRules

#endif
