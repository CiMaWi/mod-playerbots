/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PERSONWATCH_H
#define PLAYERBOTS_PERSONWATCH_H

#include "SideTypes.h"

// What a person on the side is doing, from where they are and were: nobody asks them. Free of game types
// (tests/bg-side-selftest.cpp).
namespace BgSide
{
class PersonWatch
{
public:
    // Once a second
    void See(Point const& at, bool alive, bool fights, uint32_t nowMs)
    {
        if (!alive)
        {
            _track.clear();
            return;
        }

        if (!_track.empty() && nowMs - _track.back().Ms > GAP_MS)
            _track.clear();

        _track.push_back({at, nowMs, fights});
        while (nowMs - _track.front().Ms > DWELL_MS)
            _track.erase(_track.begin());
    }

    // Stands there for a while, or fights there: works at that spot
    bool WorksAt(Point const& spot) const
    {
        if (_track.empty() || Straight(_track.back().At, spot) > AT_PLACE)
            return false;

        // Who is hit while riding past does not stay
        auto const recent = std::find_if(_track.begin(), _track.end(),
                                         [&](Step const& step) { return _track.back().Ms - step.Ms <= FIGHT_MS; });
        return (_track.back().Fights && Straight(recent->At, _track.back().At) <= FIGHT_YARDS) ||
               (Watched() && Straight(_track.front().At, _track.back().At) <= STAYS_YARDS);
    }

    // The place this person has been riding towards for a while; NO_PLACE when it does not show
    PlaceId Heading(std::vector<Place> const& places) const
    {
        constexpr float leastYards = 20.0f;
        constexpr float leastCosine = 0.94f;  // twenty degrees to either side
        if (!Watched())
            return NO_PLACE;

        Point const& from = _track.front().At;
        Point const& at = _track.back().At;
        float const moved = Straight(from, at);
        if (moved < leastYards)
            return NO_PLACE;

        PlaceId best = NO_PLACE;
        float nearest = std::numeric_limits<float>::max();
        for (Place const& place : places)
        {
            float const away = Straight(at, place.At);
            float const along = (at.X - from.X) * (place.At.X - at.X) + (at.Y - from.Y) * (place.At.Y - at.Y);
            if (away < 1.0f || along / (moved * away) < leastCosine || away >= nearest)
                continue;

            nearest = away;
            best = place.Id;
        }

        return best;
    }

private:
    static constexpr uint32_t DWELL_MS = 5000;
    static constexpr uint32_t FIGHT_MS = 2500;
    static constexpr float FIGHT_YARDS = 10.0f;  // running on foot is 14 by then
    static constexpr float STAYS_YARDS = 15.0f;  // on foot one is twice as far by then
    static constexpr uint32_t GAP_MS = 3000;

    struct Step
    {
        Point At;
        uint32_t Ms = 0;
        bool Fights = false;
    };

    // Long enough to tell
    bool Watched() const
    {
        constexpr uint32_t oneStep = 1500;
        return !_track.empty() && _track.back().Ms - _track.front().Ms + oneStep >= DWELL_MS;
    }

    std::vector<Step> _track;
};
}  // namespace BgSide

#endif
