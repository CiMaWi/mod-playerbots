/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDECOMPANY_H
#define PLAYERBOTS_SIDECOMPANY_H

#include <algorithm>
#include <unordered_map>
#include <vector>

#include "SideTypes.h"

// Those who go for a far place, with engines or for a commander fall one by one when each of them walks back alone. So
// who stands up far from the group waits where they stand for the others who do, and they set out together
namespace BgSide
{
constexpr float COMPANY_RADIUS = 40.0f;
constexpr float COMPANY_NEAR = 150.0f;        // from here on nobody waits
constexpr uint32_t COMPANY_PATIENCE = 30000;  // one wave of the spirit guide
constexpr int COMPANY_OF_A_WAVE = 12;         // more than these seldom stand up at once: they wait for a second wave

class Company
{
public:
    struct Goer
    {
        MemberId Id = NO_MEMBER;
        Point At;
        Point Goal;
    };

    // Of the goers, all alive, those who are to wait, and where. Fewer than `least` go once they are all there are, or
    // when one of them has waited long enough
    std::unordered_map<MemberId, Point> Waiting(std::vector<Goer> const& goers, int least, uint32_t nowMs)
    {
        std::erase_if(
            _since, [&](auto const& entry)
            { return std::ranges::none_of(goers, [&](Goer const& goer) { return goer.Id == entry.first; }); });
        std::vector<Goer const*> behind;
        for (Goer const& goer : goers)
        {
            Wait& wait = _since.try_emplace(goer.Id, Wait{goer.At, nowMs}).first->second;
            wait.Gone |= Straight(goer.At, goer.Goal) < COMPANY_NEAR;
            if (!wait.Gone)
                behind.push_back(&goer);
        }

        uint32_t const patience = least > COMPANY_OF_A_WAVE ? 2 * COMPANY_PATIENCE : COMPANY_PATIENCE;
        int const enough = std::min(least, static_cast<int>(behind.size()));
        std::unordered_map<MemberId, Point> waiting;
        for (Goer const* const goer : behind)
        {
            std::vector<MemberId> here;
            bool isLate = false;
            for (Goer const* const other : behind)
            {
                if (Straight(goer->At, other->At) > COMPANY_RADIUS)
                    continue;

                here.push_back(other->Id);
                isLate |= nowMs - _since[other->Id].FirstMs >= patience;
            }

            if (static_cast<int>(here.size()) >= enough || isLate)
                _leaving.insert(_leaving.end(), here.begin(), here.end());
            else
                waiting.emplace(goer->Id, _since[goer->Id].At);
        }

        for (MemberId const id : _leaving)
        {
            _since[id].Gone = true;
            waiting.erase(id);
        }

        _leaving.clear();
        return waiting;
    }

private:
    struct Wait
    {
        Point At;
        uint32_t FirstMs = 0;
        bool Gone = false;
    };
    std::unordered_map<MemberId, Wait> _since;
    std::vector<MemberId> _leaving;
};
}  // namespace BgSide

#endif
