/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDELOSSES_H
#define PLAYERBOTS_SIDELOSSES_H

#include <algorithm>
#include <unordered_map>
#include <vector>

#include "SideTypes.h"

// Attacks on places that have failed: who stands up again does not go back into the same fight one by one
namespace BgSide
{
class LostAttacks
{
public:
    // One pass, before the tasks are given out anew: the places nobody is to be sent to for now
    std::vector<PlaceId> Listen(SideState const& state)
    {
        for (Member const& member : state.Members)
        {
            if (member.Alive)
            {
                _seenAt[member.Id] = member.At;
                continue;
            }
            // While dead it is at the graveyard: where it fell is where the last pass saw it
            auto const last = _seenAt.find(member.Id);
            if (last == _seenAt.end())
                continue;

            if (AttacksPlace(member) && IsNear(state, last->second, member.Holds->Place))
                _goals[member.Holds->Place].FellMs.push_back(state.NowMs);
            _seenAt.erase(last);
        }

        std::vector<PlaceId> closed;
        for (Place const& place : state.Places)
        {
            auto const found = _goals.find(place.Id);
            if (found == _goals.end())
                continue;

            Goal& goal = found->second;
            if (place.Owner == Side::Us || place.Assault == Side::Us)
            {
                _goals.erase(found);
                continue;
            }

            std::erase_if(goal.FellMs, [&](uint32_t fellMs) { return state.NowMs - fellMs > WAVE_MS; });
            if (IsLost(state, place, static_cast<int>(goal.FellMs.size())))
            {
                goal.ClosedMs = state.NowMs;
                goal.Closed = true;
                goal.FellMs.clear();
            }
            goal.Closed = goal.Closed && state.NowMs - goal.ClosedMs < WAVE_MS;
            if (goal.Closed)
                closed.push_back(place.Id);
        }
        return closed;
    }

private:
    static constexpr uint32_t WAVE_MS = 30000;  // between two times the dead stand up
    static constexpr int FEWEST_FALLEN = 3;
    static constexpr float NEAR = 100.0f;  // a fight for the place; a rider covers 70 yd between two passes

    struct Goal
    {
        std::vector<uint32_t> FellMs;
        uint32_t ClosedMs = 0;
        bool Closed = false;
    };

    static bool AttacksPlace(Member const& member)
    {
        return member.Holds && member.Holds->Kind == TaskKind::Take && member.Holds->Place != NO_PLACE;
    }

    static bool IsNear(SideState const& state, Point const& at, PlaceId id)
    {
        auto const place = std::ranges::find(state.Places, id, &Place::Id);
        return place != state.Places.end() && Straight(at, place->At) <= NEAR;
    }

    // Half of them have fallen and the others are not more than the defenders
    static bool IsLost(SideState const& state, Place const& place, int fallen)
    {
        int const enemies = state.Enemies(place.At).Number;
        if (fallen < FEWEST_FALLEN || !enemies)
            return false;

        int const left = static_cast<int>(
            std::count_if(state.Members.begin(), state.Members.end(), [&](Member const& member)
                          { return member.Alive && AttacksPlace(member) && member.Holds->Place == place.Id; }));
        return left <= fallen && left <= enemies;
    }

    std::unordered_map<PlaceId, Goal> _goals;
    std::unordered_map<MemberId, Point> _seenAt;  // of who was alive at the last pass
};
}  // namespace BgSide

#endif
