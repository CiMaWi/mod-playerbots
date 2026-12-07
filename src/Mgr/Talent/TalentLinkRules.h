/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TALENTLINKRULES_H
#define _PLAYERBOT_TALENTLINKRULES_H

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// The rules of a premade talent link (Playerbots.PremadeSpecLink.<class>.<spec>.<level>), over a plain table of
// the class's talents so a selftest (and a later step on new links) needs no server: it parses, has the points of
// its level, and its order (ParseTempTalentsOrder's: a tab's talents by row and column, one point at a time) respects
// the rows' gate (5 points per row spent in the tab first) and every talent's prerequisite.
namespace TalentLinkRules
{
struct Talent
{
    std::uint32_t id = 0;
    std::uint32_t row = 0;
    std::uint32_t col = 0;
    std::uint32_t maxRank = 0;
    std::uint32_t dependsOn = 0;      // the prerequisite's talent id, 0 none
    std::uint32_t dependsOnRank = 0;  // the DBC's value: the rank needed is this + 1
};

// The class's three talent tabs, each sorted by row, then column (the order a link's digits run in)
using Tabs = std::array<std::vector<Talent>, 3>;

inline std::vector<std::string> SplitTabs(std::string const& link)
{
    std::vector<std::string> parts(1);
    for (char c : link)
    {
        if (c == '-')
            parts.emplace_back();
        else
            parts.back() += c;
    }
    return parts;
}

// "" when the link is fine, else the first fault, starting with its kind: parse, tabs, extra, rank, points, row,
// prereq. A level of 60, 70 or 80 asks for exactly level - 9 points; other levels for at most that many.
inline std::string Check(Tabs const& tabs, std::string const& link, std::uint32_t level)
{
    std::vector<std::string> const parts = SplitTabs(link);
    if (parts.size() > 3)
        return "tabs: " + std::to_string(parts.size()) + " tabs";

    std::uint32_t total = 0;
    for (std::size_t tab = 0; tab < parts.size(); ++tab)
    {
        std::vector<Talent> const& talents = tabs[tab];
        std::string const& digits = parts[tab];
        std::map<std::uint32_t, std::uint32_t> learned;  // talent id -> rank so far
        std::uint32_t spent = 0;
        for (std::size_t i = 0; i < digits.size(); ++i)
        {
            if (digits[i] < '0' || digits[i] > '9')
                return std::string("parse: '") + digits[i] + "' is no digit";
            std::uint32_t const want = static_cast<std::uint32_t>(digits[i] - '0');
            if (i >= talents.size())
            {
                if (want)
                    return "extra: digit " + std::to_string(i + 1) + " in tab " + std::to_string(tab) + " of " +
                           std::to_string(talents.size()) + " talents";
                continue;
            }
            Talent const& talent = talents[i];
            if (want > talent.maxRank)
                return "rank: " + std::to_string(want) + " over max " + std::to_string(talent.maxRank) + " at row " +
                       std::to_string(talent.row) + " col " + std::to_string(talent.col) + " of tab " +
                       std::to_string(tab);
            for (std::uint32_t rank = 1; rank <= want; ++rank)
            {
                if (spent < talent.row * 5)
                    return "row: row " + std::to_string(talent.row) + " col " + std::to_string(talent.col) +
                           " of tab " + std::to_string(tab) + " with " + std::to_string(spent) + " points spent";
                if (talent.dependsOn)
                {
                    auto const it = learned.find(talent.dependsOn);
                    if (it == learned.end() || it->second < talent.dependsOnRank + 1)
                        return "prereq: row " + std::to_string(talent.row) + " col " + std::to_string(talent.col) +
                               " of tab " + std::to_string(tab) + " needs talent " + std::to_string(talent.dependsOn) +
                               " rank " + std::to_string(talent.dependsOnRank + 1);
                }
                ++spent;
                learned[talent.id] = rank;
            }
        }
        total += spent;
    }

    std::uint32_t const cap = level > 9 ? level - 9 : 0;
    bool const exact = level == 60 || level == 70 || level == 80;
    if (exact ? total != cap : total > cap)
        return "points: " + std::to_string(total) + (exact ? " but " : " over ") + std::to_string(cap) + " at level " +
               std::to_string(level);
    return {};
}
}  // namespace TalentLinkRules

#endif
