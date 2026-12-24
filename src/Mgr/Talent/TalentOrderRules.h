/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TALENTORDERRULES_H
#define _PLAYERBOT_TALENTORDERRULES_H

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <vector>

// The order in which a bot below the cap learns its premade link (class matchups VM29): buttons first. The link read
// row by row fills every passive on the way, so Mortal Strike came at 49 instead of 40. Here each talent that teaches
// a button is learned as soon as its row can open, the main tree's from the top row down, with only the filler the row
// asks for; the rest of the link follows in its own order. A talent that decides how the bot plays comes with them. The
// end is the same link. Pure: PlayerbotAIConfig reads the talents, tests/talent-link-selftest.cpp proves the order over
// every premade link
namespace TalentOrderRules
{
struct Talent
{
    std::uint32_t id = 0;
    std::uint32_t tab = 0;
    std::uint32_t row = 0;
    std::uint32_t col = 0;
    std::uint32_t dependsOn = 0;      // the prerequisite's talent id, 0 none
    std::uint32_t dependsOnRank = 0;  // the DBC's value: the rank needed is this + 1
    bool button = false;              // its first rank is no passive spell
    std::uint32_t rank = 0;           // the rank the link takes
};

// Raise the talent to this rank. A talent may come more than once, each time with a higher rank
struct Step
{
    std::uint32_t tab = 0;
    std::uint32_t row = 0;
    std::uint32_t col = 0;
    std::uint32_t rank = 0;
};

constexpr std::uint32_t POINTS_PER_ROW = 5;

// Thick Hide, passive: at its last rank a feral druid plays the bear, without it the cat (druid::PlaysCat). Late, a
// young bear would fight as a cat until then
constexpr std::uint32_t TALENT_THICK_HIDE = 794;

constexpr bool DecidesTheRole(Talent const& talent) { return talent.id == TALENT_THICK_HIDE; }

constexpr bool RowOpen(std::uint32_t pointsInTab, std::uint32_t row) { return pointsInTab >= POINTS_PER_ROW * row; }

namespace Detail
{
class Buyer
{
public:
    explicit Buyer(std::vector<Talent> const& link) : _link(link) {}

    // The talent at the rank, after its prerequisite and the filler its row asks for
    void Reach(Talent const& talent, std::uint32_t want)
    {
        if (_ranks[talent.id] >= want)
            return;
        if (Talent const* const need = Find(talent.dependsOn))
            Reach(*need, std::min(talent.dependsOnRank + 1, need->rank));
        for (Talent const& filler : _link)
        {
            if (RowOpen(_points[talent.tab], talent.row))
                break;
            if (filler.tab != talent.tab || filler.row >= talent.row || !RowOpen(_points[talent.tab], filler.row))
                continue;
            Talent const* const before = Find(filler.dependsOn);
            if (before && _ranks[before->id] < filler.dependsOnRank + 1)
                continue;
            std::uint32_t const missing = POINTS_PER_ROW * talent.row - _points[talent.tab];
            Buy(filler, std::min(filler.rank, _ranks[filler.id] + missing));
        }
        Buy(talent, want);
    }

    std::vector<Step> steps;

private:
    Talent const* Find(std::uint32_t id) const
    {
        auto const found = std::find_if(_link.begin(), _link.end(), [id](Talent const& one) { return one.id == id; });
        return id && found != _link.end() ? &*found : nullptr;
    }

    void Buy(Talent const& talent, std::uint32_t want)
    {
        std::uint32_t& have = _ranks[talent.id];
        if (have >= want)
            return;
        _points[talent.tab] += want - have;
        have = want;
        steps.push_back({talent.tab, talent.row, talent.col, want});
    }

    std::vector<Talent> const& _link;
    std::map<std::uint32_t, std::uint32_t> _ranks;   // by talent id
    std::map<std::uint32_t, std::uint32_t> _points;  // by tab
};
}  // namespace Detail

// link: the talents in the link's own order, the main tree's first, each once
inline std::vector<Step> ButtonsFirst(std::vector<Talent> const& link)
{
    if (link.empty())
        return {};
    std::uint32_t const main = link.front().tab;
    std::vector<Talent> buttons;
    std::copy_if(link.begin(), link.end(), std::back_inserter(buttons),
                 [](Talent const& one) { return one.button || DecidesTheRole(one); });
    std::stable_sort(buttons.begin(), buttons.end(),
                     [main](Talent const& one, Talent const& other)
                     {
                         if ((one.tab == main) != (other.tab == main))
                             return one.tab == main;
                         return one.row != other.row ? one.row < other.row : one.col < other.col;
                     });
    Detail::Buyer buyer(link);
    for (Talent const& talent : buttons)
        buyer.Reach(talent, DecidesTheRole(talent) ? talent.rank : 1);
    for (Talent const& talent : link)
        buyer.Reach(talent, talent.rank);
    return buyer.steps;
}
}  // namespace TalentOrderRules

#endif
