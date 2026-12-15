/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SEATFIT_H
#define _PLAYERBOT_SEATFIT_H

#include <algorithm>
#include <cstdint>
#include <span>

// Groups and guilds WS17d (plan 3.11 point 4; decisions WS.47, WS.51): how well a newcomer fills a group's gap, by the
// class and spec it would add. Pure and game-free (K6): the join rule (QuestGroupRules::Join), the camp trigger and
// assembly's seating (AssemblyRules::MatchTakers) all read it, so one rule says what a missing class is worth.
// tests/quest-group-rules-selftest.cpp and tests/assembly-rules-selftest.cpp prove it
namespace Planner
{
namespace QuestGroupRules
{
// A bot as the fit sees it: its class, its main talent tab and whether its spec heals
struct Seat
{
    std::uint8_t classId{0};  // 0: unknown (then the fit is 0)
    std::uint8_t spec{0};     // the main talent tab plus one; 0: unknown (a seat after a reload)
    bool heals{false};

    bool operator==(Seat const&) const = default;
};

// The fit's points (Playerbots.QuestGroup.Fit*); first values, read from the nights
struct FitTuning
{
    std::uint32_t FitHealer = 10;   // 0..50: a healing spec while the group has none
    std::uint32_t FitNewClass = 5;  // 0..50: a class not in the group
    std::uint32_t FitSameSpec = 5;  // 0..50: points taken off for the same class and spec (the fit is minus this)
};

// The newcomer's fit with `members`: a healing spec while none of them heals +FitHealer (a healer has no second bonus);
// else a class not among them +FitNewClass; else the same class and spec -FitSameSpec; a class present in another spec,
// or an unknown spec, 0
inline int Fit(Seat const& newcomer, std::span<Seat const> members, FitTuning const& tuning)
{
    if (!newcomer.classId)
        return 0;

    bool groupHeals = false;
    bool classPresent = false;
    bool specPresent = false;
    for (Seat const& member : members)
    {
        groupHeals = groupHeals || member.heals;
        if (member.classId == newcomer.classId)
        {
            classPresent = true;
            specPresent = specPresent || (newcomer.spec && member.spec == newcomer.spec);
        }
    }

    if (newcomer.heals && !groupHeals)
        return static_cast<int>(tuning.FitHealer);
    if (!classPresent)
        return static_cast<int>(tuning.FitNewClass);
    return specPresent ? -static_cast<int>(tuning.FitSameSpec) : 0;
}

// The share of its own rate the fit moves the join's bar by: the points as percent, never beyond the stay margin, so
// nobody joins on figures it would leave on (WS.51's bound)
inline float FitShare(int points, std::uint32_t stayMarginPercent)
{
    int const cap = static_cast<int>(stayMarginPercent);
    return static_cast<float>(std::clamp(points, -cap, cap)) / 100.0f;
}

// A partner the camp trigger may ask: its fit, its yards from the target and its guid
struct Partner
{
    int fit{0};
    float yards{0.0f};
    std::uint64_t guid{0};
};

// The best fit first, then the nearer, then the lower guid: a total order, so the pick does not depend on the order
// the bots were seen in
inline bool BetterPartner(Partner const& a, Partner const& b)
{
    if (a.fit != b.fit)
        return a.fit > b.fit;
    if (a.yards != b.yards)
        return a.yards < b.yards;
    return a.guid < b.guid;
}
}  // namespace QuestGroupRules
}  // namespace Planner

#endif
