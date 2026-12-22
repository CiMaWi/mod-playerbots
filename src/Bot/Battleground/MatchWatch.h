/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MATCHWATCH_H
#define PLAYERBOTS_MATCHWATCH_H

#include <array>
#include <cstdint>

// What a player keeps in mind of a match because the match shows only the present: who held an assaulted place, when
// its time is up, who scored last. By team, for both sides; free of game types (tests/bg-watch-selftest.cpp).
namespace BgSide
{
using Team = uint8_t;
constexpr Team NO_TEAM = 2;
constexpr size_t TEAMS = 2;

class PlaceWatch
{
public:
    // `holder` and `assault` as the match shows them now; true when either is new
    bool See(Team holder, Team assault, uint32_t nowMs, uint32_t lastsMs)
    {
        bool const isNew = holder != _holder || assault != _assault;
        if (assault != _assault)
            _turnsAtMs = assault == NO_TEAM ? 0 : nowMs + lastsMs;
        // While its time runs the place still belongs to the side that held it
        if (holder != NO_TEAM || assault == NO_TEAM)
            _owner = holder;
        _holder = holder;
        _assault = assault;
        return isNew;
    }

    Team Owner() const { return _owner; }
    Team Assault() const { return _assault; }
    uint32_t TurnsAtMs() const { return _turnsAtMs; }

private:
    Team _holder = NO_TEAM;
    Team _owner = NO_TEAM;
    Team _assault = NO_TEAM;
    uint32_t _turnsAtMs = 0;
};

// A flag's state is any number of the map's own; its time runs from the change
class FlagWatch
{
public:
    bool See(uint8_t state, uint32_t nowMs)
    {
        if (state == _state)
            return false;
        _state = state;
        _sinceMs = nowMs;
        return true;
    }

    uint32_t SinceMs() const { return _sinceMs; }

private:
    uint8_t _state = 0;
    uint32_t _sinceMs = 0;
};

class CaptureWatch
{
public:
    bool See(std::array<uint32_t, TEAMS> const& scores, uint32_t nowMs)
    {
        bool isNew = false;
        for (Team team = 0; team < TEAMS; ++team)
            if (scores[team] > _scores[team])
            {
                _last = team;
                _atMs = nowMs;
                isNew = true;
            }
        _scores = scores;
        return isNew;
    }

    Team Last() const { return _last; }
    // Whether the last capture is no older than this
    bool Within(uint32_t nowMs, uint32_t ageMs) const { return _last != NO_TEAM && nowMs - _atMs < ageMs; }
    uint32_t AtMs() const { return _atMs; }

private:
    std::array<uint32_t, TEAMS> _scores = {};
    Team _last = NO_TEAM;
    uint32_t _atMs = 0;
};
}  // namespace BgSide

#endif
