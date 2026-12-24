/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TEAMACTIVITYRULES_H
#define _PLAYERBOT_TEAMACTIVITYRULES_H

#include <cstdint>
#include <unordered_map>

// What an arena team is doing and who may take it. Pure: tests/team-activity-selftest.cpp runs the same code
namespace TeamActivityRules
{
// In the order in which they answer for a team that several hold true for
enum class State : std::uint8_t
{
    Free,
    Moving,    // departs to or arrives from another server
    Playing,   // a member is in a battleground or arena
    Reserved,  // the matchmaker prepares or runs its match
    Queued,    // a member waits in a battleground or arena queue
    Pinned     // a real player has to do with it
};

enum class Use : std::uint8_t
{
    Match,   // the matchmaker draws it
    Depart,  // it goes to another server; a queue or a match only makes it wait
    Members  // a member leaves or joins
};

struct Facts
{
    bool Moving = false;
    bool Playing = false;
    bool Reserved = false;
    bool Queued = false;
    bool Pinned = false;
};

inline State StateOf(Facts const& facts)
{
    if (facts.Moving)
        return State::Moving;

    if (facts.Playing)
        return State::Playing;

    if (facts.Reserved)
        return State::Reserved;

    if (facts.Queued)
        return State::Queued;

    return facts.Pinned ? State::Pinned : State::Free;
}

// What stands in the way of a use; Free: nothing
inline State Obstacle(Facts facts, Use use)
{
    if (use == Use::Depart)
        facts.Playing = facts.Queued = false;

    if (use == Use::Members)
        facts.Pinned = false;

    return StateOf(facts);
}

// The two claims on a team: a match the matchmaker prepares, a move. One holder at a time
class Claims
{
public:
    enum class Kind : std::uint8_t
    {
        Match,
        Move
    };

    // False when the other kind holds the team; a second claim of the same kind changes nothing
    bool Take(std::uint32_t teamId, Kind kind) { return _held.try_emplace(teamId, kind).first->second == kind; }

    void Release(std::uint32_t teamId, Kind kind)
    {
        if (Holds(teamId, kind))
            _held.erase(teamId);
    }

    bool Holds(std::uint32_t teamId, Kind kind) const
    {
        auto const it = _held.find(teamId);
        return it != _held.end() && it->second == kind;
    }

    bool IsHeld(std::uint32_t teamId) const { return _held.contains(teamId); }
    bool Empty() const { return _held.empty(); }

private:
    std::unordered_map<std::uint32_t, Kind> _held;
};
}  // namespace TeamActivityRules

#endif
