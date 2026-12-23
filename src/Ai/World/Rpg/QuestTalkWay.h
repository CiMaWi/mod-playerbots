/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTTALKWAY_H
#define _PLAYERBOT_QUESTTALKWAY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

// The way through a talk's pages to the one whose option credits a quest (questing-coverage WQC1). A gossip menu's
// option opens the next menu; the gather asks which options lead on, the executor picks them page by page. An option
// off the way is never picked: a wrong answer can end the talk or turn the talker on the player. No game header
namespace Planner
{
namespace TalkWay
{
// A gossip menu's option: the menu and the option's list id
using Choice = std::pair<std::uint32_t, std::uint32_t>;

// An option of a menu and the menu it opens
struct Opens
{
    std::uint32_t option{0};
    std::uint32_t menu{0};
};

// The choices that lead one page nearer to the menu `goal` from any menu a talk can open with, by menu and option;
// empty when a talk opens with it, nothing when no page leads there. `opensOf(menu)` lists the menu's options
template <typename OpensOf>
std::optional<std::vector<Choice>> Find(std::vector<std::uint32_t> const& first, std::uint32_t goal, OpensOf opensOf)
{
    std::unordered_map<std::uint32_t, std::vector<Opens>> pages;
    std::vector<std::uint32_t> menus;
    auto const add = [&pages, &menus](std::uint32_t menu)
    {
        if (pages.try_emplace(menu).second)
            menus.push_back(menu);
    };
    for (std::uint32_t const menu : first)
        add(menu);
    for (std::size_t i = 0; i < menus.size(); ++i)
    {
        std::uint32_t const menu = menus[i];
        std::vector<Opens> const opens = opensOf(menu);
        for (Opens const& next : opens)
            add(next.menu);
        pages[menu] = opens;
    }
    if (!pages.count(goal))
        return std::nullopt;

    std::vector<Choice> way;
    std::unordered_map<std::uint32_t, std::size_t> yet{{goal, 0}};  // pages to the goal
    for (std::size_t distance = 1; distance <= menus.size(); ++distance)
    {
        std::vector<std::uint32_t> found;
        for (std::uint32_t const menu : menus)
        {
            if (yet.count(menu))
                continue;
            std::size_t const before = way.size();
            for (Opens const& next : pages[menu])
                if (auto const it = yet.find(next.menu); it != yet.end() && it->second == distance - 1)
                    way.emplace_back(menu, next.option);
            if (way.size() != before)
                found.push_back(menu);
        }
        if (found.empty())
            break;
        for (std::uint32_t const menu : found)
            yet[menu] = distance;
    }
    std::sort(way.begin(), way.end());
    way.erase(std::unique(way.begin(), way.end()), way.end());
    return way;
}

// The option to pick on the open menu: the first of the way's the menu shows (a condition may hide one)
template <typename Shown>
std::optional<std::uint32_t> Next(std::vector<Choice> const& way, std::uint32_t menu, Shown shown)
{
    for (auto const& [from, option] : way)
        if (from == menu && shown(option))
            return option;
    return std::nullopt;
}
}  // namespace TalkWay
}  // namespace Planner

#endif
