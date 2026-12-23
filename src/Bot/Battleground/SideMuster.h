/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDEMUSTER_H
#define PLAYERBOTS_SIDEMUSTER_H

#include <unordered_set>

#include "SideTypes.h"

// Those who go for a flag meet at a point before their own lanes and set out from it together
namespace BgSide
{
constexpr float MUSTER_RADIUS = 30.0f;
constexpr float MUSTER_PASSED = 40.0f;  // this much nearer to the goal than the point is: it does not turn back

class Muster
{
public:
    struct Goer
    {
        MemberId Id = NO_MEMBER;
        Point At;
        bool Alive = true;
    };

    // Who of the goers waits at the point or is on its way there; the others are to go on. They set out when `least` of
    // them (or all, when they are fewer) are there, or `longestMs` after the first came.
    std::vector<MemberId> Waiting(std::vector<Goer> const& goers, Point const& at, Point const& goal, int least,
                                  uint32_t longestMs, uint32_t nowMs)
    {
        std::erase_if(_gone,
                      [&](MemberId id) {
                          return std::none_of(goers.begin(), goers.end(),
                                              [&](Goer const& goer) { return goer.Id == id && goer.Alive; });
                      });
        int here = 0;
        std::vector<MemberId> waiting;
        for (Goer const& goer : goers)
        {
            if (!goer.Alive || _gone.contains(goer.Id))
                continue;
            if (Straight(goer.At, goal) < Straight(at, goal) - MUSTER_PASSED)
            {
                _gone.insert(goer.Id);
                continue;
            }
            waiting.push_back(goer.Id);
            here += Straight(goer.At, at) <= MUSTER_RADIUS;
        }
        if (!here)
        {
            _firstMs.reset();
            return waiting;
        }
        if (!_firstMs)
            _firstMs = nowMs;
        if (here < std::min<int>(least, static_cast<int>(goers.size())) && nowMs - *_firstMs < longestMs)
            return waiting;
        for (Goer const& goer : goers)
            if (goer.Alive && Straight(goer.At, at) <= MUSTER_RADIUS)
                _gone.insert(goer.Id);
        _firstMs.reset();
        std::erase_if(waiting, [&](MemberId id) { return _gone.contains(id); });
        return waiting;
    }

private:
    std::unordered_set<MemberId> _gone;
    std::optional<uint32_t> _firstMs;
};
}  // namespace BgSide

#endif
