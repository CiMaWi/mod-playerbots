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
constexpr float MUSTER_PASSED = 40.0f;      // this much nearer to the goal than the point is: on its way
constexpr float MUSTER_NEAR_GOAL = 150.0f;  // from here on nobody turns back
constexpr int MUSTER_FEWEST = 3;            // who go on without the others
constexpr uint32_t MUSTER_PATIENCE = 3;     // times longestMs: then fewer go, too
constexpr float MUSTER_COMPANY = 45.0f;     // who is this near on the way belongs together

// What somebody on the way knows of the next fight
struct Meeting
{
    int Ours = 1;  // with itself
    int Theirs = 0;
    bool Fights = false;  // already
};

constexpr float MEETING_OURS = 50.0f;    // who is this near takes part from the start
constexpr float MEETING_THEIRS = 70.0f;  // seen in time to turn round

// Whether it turns back to its people. Who does goes on turning back until they are as many as the enemies; who fights
// already fights on.
inline bool GivesWay(Meeting const& meeting, uint8_t margin, bool before)
{
    if (!margin || meeting.Fights)
        return false;
    return meeting.Theirs >= meeting.Ours + (before ? 1 : margin);
}

// So often it turns back on its way to one task: then it goes on, or enemies who stay on the way would keep it for ever
constexpr int TURNS_A_TASK = 2;
inline bool MayTurn(int turns, bool before) { return before || turns < TURNS_A_TASK; }

// Where who gives way goes on a map without a muster point: to the nearest of its people out of the meeting who has
// fewer enemies around. Nothing: there is nobody to go to
template <class Known>
std::optional<Point> BackTo(Point const& from, int theirs, std::vector<Point> const& people, Known const& known)
{
    constexpr float farthest = 250.0f;  // farther away the place it goes to is lost for certain
    std::optional<Point> back;
    for (Point const& at : people)
    {
        float const yards = Straight(at, from);
        if (yards > MEETING_OURS && yards <= farthest && (!back || yards < Straight(*back, from)) &&
            known(at).Number < theirs)
            back = at;
    }
    return back;
}

class Muster
{
public:
    struct Goer
    {
        MemberId Id = NO_MEMBER;
        Point At;
        bool Alive = true;
        Point Goal;
    };

    // Who of the goers waits at the point or is on its way there; the others are to go on. They set out when `least` of
    // them (or all, when they are fewer) are there, or, once a few are, `longestMs` after the first came. After a few
    // times as long whoever is there goes: the others are held up elsewhere. With `keeps`, only who has so many past
    // the point near it, with itself, goes on; the others turn back, even while others of the side are far ahead.
    std::vector<MemberId> Waiting(std::vector<Goer> const& goers, Point const& at, int least, uint32_t longestMs,
                                  uint32_t nowMs, int keeps = 0)
    {
        std::erase_if(_gone,
                      [&](MemberId id) {
                          return std::none_of(goers.begin(), goers.end(),
                                              [&](Goer const& goer) { return goer.Id == id && goer.Alive; });
                      });
        int const all = static_cast<int>(goers.size());
        if (_gone.empty())
            _fewest = _size = MUSTER_FEWEST;
        int const fewest = std::min(_fewest, all);
        auto const isPast = [&](Goer const& goer)
        { return _gone.contains(goer.Id) || Straight(goer.At, goer.Goal) < Straight(at, goer.Goal) - MUSTER_PASSED; };
        auto const isNear = [&](Goer const& goer) { return Straight(goer.At, goer.Goal) < MUSTER_NEAR_GOAL; };
        bool const manyPast = std::count_if(goers.begin(), goers.end(),
                                            [&](Goer const& goer) { return goer.Alive && isPast(goer); }) >= fewest;
        int const company = std::min({keeps, all, _size});
        auto const goesOn = [&](Goer const& goer)
        {
            if (!keeps)
                return manyPast;
            return std::count_if(
                       goers.begin(), goers.end(), [&](Goer const& other)
                       { return other.Alive && isPast(other) && Straight(other.At, goer.At) <= MUSTER_COMPANY; }) >=
                   company;
        };
        int here = 0;
        std::vector<MemberId> waiting;
        std::vector<MemberId> going;
        for (Goer const& goer : goers)
        {
            if (!goer.Alive)
                continue;
            if (isNear(goer) || (isPast(goer) && goesOn(goer)))
            {
                going.push_back(goer.Id);
                continue;
            }
            // One or two who are left of a group turn back for the next one
            waiting.push_back(goer.Id);
            here += Straight(goer.At, at) <= MUSTER_RADIUS;
        }
        _gone = {going.begin(), going.end()};
        if (!here)
        {
            _firstMs.reset();
            return waiting;
        }
        if (!_firstMs)
            _firstMs = nowMs;
        uint32_t const waited = nowMs - *_firstMs;
        bool const isFull = here >= std::min(least, all);
        if (!isFull && (here < MUSTER_FEWEST || waited < longestMs) && waited < MUSTER_PATIENCE * longestMs)
            return waiting;
        _fewest = std::min(here, MUSTER_FEWEST);
        _size = here;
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
    int _fewest = MUSTER_FEWEST;  // of the group that set out last
    int _size = MUSTER_FEWEST;
};
}  // namespace BgSide

#endif
