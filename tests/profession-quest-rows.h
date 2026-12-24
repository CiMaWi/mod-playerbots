/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PROFESSIONQUESTROWS_H
#define _PLAYERBOT_PROFESSIONQUESTROWS_H

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ProfessionQuests.h"

namespace ProfessionQuestRows
{
inline std::vector<std::string> Fields(std::string const& text, char separator)
{
    std::vector<std::string> fields;
    std::size_t start = 0;
    for (std::size_t at; (at = text.find(separator, start)) != std::string::npos; start = at + 1)
        fields.push_back(text.substr(start, at - start));
    fields.push_back(text.substr(start));
    return fields;
}

inline std::vector<std::vector<std::uint32_t>> Triples(std::string const& text)
{
    std::vector<std::vector<std::uint32_t>> triples;
    for (std::string const& part : Fields(text, ','))
        if (!part.empty())
        {
            triples.emplace_back();
            for (std::string const& number : Fields(part, ':'))
                triples.back().push_back(static_cast<std::uint32_t>(std::stoul(number)));
        }
    return triples;
}

// The rows of tests/fixtures/profession-quests.tsv as the gather makes them; the sides and the reasons are the rules'
inline std::vector<Recipes::QuestSource> Rows(std::string const& text)
{
    std::vector<Recipes::QuestSource> rows;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::vector<std::string> const f = Fields(line, '\t');
        auto const number = [&f](std::size_t i) { return static_cast<std::uint32_t>(std::stoul(f.at(i))); };
        Recipes::QuestSource row;
        row.quest = number(0);
        row.out = Recipes::QuestOutOf(
            {number(2), number(3) != 0, number(4) != 0, number(5) != 0, number(6) != 0, number(7) != 0});
        row.races = number(8);
        row.classes = number(9);
        row.minLevel = number(10);
        row.skill = static_cast<std::uint16_t>(number(11));
        row.points = number(12);
        row.standingFaction = number(13);
        row.standing = std::stoi(f.at(14));
        row.group = std::stoi(f.at(15));
        for (std::string const& before : Fields(f.at(16), ','))
            if (!before.empty())
                row.before.push_back(std::stoi(before));
        for (std::vector<std::uint32_t> const& ask : Triples(f.at(17)))
            row.asks.push_back({ask.at(0), ask.at(1), ask.at(2) != 0});
        for (std::vector<std::uint32_t> const& teach : Triples(f.at(18)))
            row.teaches.push_back({teach.at(0), teach.at(1), teach.at(2) != 0});
        rows.push_back(std::move(row));
    }
    return rows;
}
}  // namespace ProfessionQuestRows

#endif
