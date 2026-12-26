/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GLYPHFIXTURES_H
#define _PLAYERBOT_GLYPHFIXTURES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "GlyphRules.h"

// The glyph items, the slots and the spells a class or a premade spec has by level (tests/fixtures/glyph-dump.tsv), and
// the lists of conf/playerbots.conf.dist, as GlyphRules.h reads them
namespace GlyphFixtures
{
using Spec = std::pair<std::uint32_t, std::uint32_t>;  // class, premade spec

struct Item
{
    GlyphRules::Glyph glyph;
    std::uint32_t stack{0};
    bool research{false};  // a discovery teaches it
    std::string name;
    std::vector<GlyphRules::AuraMask> effects;
};

struct Learned
{
    std::uint32_t level{0};
    GlyphRules::SpellMask spell;
};

struct Data
{
    std::map<std::uint32_t, Item> items;
    GlyphRules::Slots slots{};
    std::map<std::uint32_t, std::vector<Learned>> classSpells;
    std::map<std::uint32_t, std::map<Spec, std::vector<Learned>>> talents;  // by level cap: the cap's premade link
    std::map<Spec, std::vector<std::uint32_t>> lists;                       // item ids
    std::map<Spec, std::string> names;

    [[nodiscard]] std::vector<GlyphRules::Glyph> ListOf(Spec const& spec) const
    {
        std::vector<GlyphRules::Glyph> list;
        for (std::uint32_t const item : lists.at(spec))
            if (auto const found = items.find(item); found != items.end())
                list.push_back(found->second.glyph);
        return list;
    }

    [[nodiscard]] std::vector<GlyphRules::SpellMask> SpellsOf(Spec const& spec, std::uint32_t level,
                                                              std::uint32_t cap = 80) const
    {
        std::vector<GlyphRules::SpellMask> spells;
        auto const add = [&spells, level](std::vector<Learned> const& rows)
        {
            for (Learned const& row : rows)
                if (row.level <= level)
                    spells.push_back(row.spell);
        };
        if (auto const found = classSpells.find(spec.first); found != classSpells.end())
            add(found->second);
        if (auto const found = talents.at(cap).find(spec); found != talents.at(cap).end())
            add(found->second);
        return spells;
    }
};

inline std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> fields;
    std::istringstream in(text);
    std::string field;
    while (std::getline(in, field, separator))
        fields.push_back(field);
    return fields;
}

inline std::uint32_t Number(std::string const& text, int base = 10)
{
    return static_cast<std::uint32_t>(std::stoul(text, nullptr, base));
}

inline Data Load(std::string const& repo)
{
    Data data;
    std::map<std::uint32_t, std::vector<GlyphRules::SpellMask>> all;  // by class: every spell it can learn
    auto const maskOf = [](std::vector<std::string> const& fields, std::size_t family)
    {
        return GlyphRules::SpellMask{
            Number(fields.at(family)),
            {Number(fields.at(family + 1), 16), Number(fields.at(family + 2), 16), Number(fields.at(family + 3), 16)}};
    };
    std::ifstream dump(repo + "/tests/fixtures/glyph-dump.tsv", std::ios::binary);
    std::string line;
    while (std::getline(dump, line))
    {
        std::vector<std::string> const f = Split(line, '\t');
        if (f.empty() || f[0][0] == '#')
            continue;
        if (f[0] == "S")
            data.slots.at(Number(f.at(1))).minor = Number(f.at(2)) != 0;
        else if (f[0] == "C")
        {
            data.classSpells[Number(f.at(1))].push_back({Number(f.at(2)), maskOf(f, 3)});
            all[Number(f.at(1))].push_back(maskOf(f, 3));
        }
        else if (f[0] == "T")
            data.talents[Number(f.at(3))][{Number(f.at(1)), Number(f.at(2))}].push_back(
                {Number(f.at(4)), maskOf(f, 5)});
        else if (f[0] == "K")
            all[Number(f.at(1))].push_back(maskOf(f, 2));
        else if (f[0] == "G")
        {
            Item item;
            item.glyph = {Number(f.at(1)), Number(f.at(2)), Number(f.at(3)) != 0,
                          Number(f.at(4)), Number(f.at(5)), {Number(f.at(8)), {}}};
            item.stack = Number(f.at(6));
            item.research = Number(f.at(7)) != 0;
            for (std::string const& effect : Split(f.at(9), ','))
            {
                std::vector<std::string> const part = Split(effect, ':');
                item.effects.push_back(
                    {Number(part.at(0)), {Number(part.at(1), 16), Number(part.at(2), 16), Number(part.at(3), 16)}});
            }
            item.name = f.at(10);
            data.items.emplace(item.glyph.item, item);
        }
    }
    for (auto& [entry, item] : data.items)
        for (auto const& [cls, spells] : all)
            if (item.glyph.classMask & 1u << (cls - 1))
                item.glyph.changes = GlyphRules::ChangesOf(item.glyph.changes.family, item.effects, spells);

    std::ifstream conf(repo + "/conf/playerbots.conf.dist", std::ios::binary);
    std::string const glyphKey = "Playerbots.PremadeSpecGlyph.";
    std::string const nameKey = "Playerbots.PremadeSpecName.";
    while (std::getline(conf, line))
    {
        bool const list = line.rfind(glyphKey, 0) == 0;
        if (!list && line.rfind(nameKey, 0) != 0)
            continue;
        std::size_t const equals = line.find(" = ");
        std::size_t const key = (list ? glyphKey : nameKey).size();
        std::vector<std::string> const at = Split(line.substr(key, equals - key), '.');
        Spec const spec{Number(at.at(0)), Number(at.at(1))};
        std::string const value = line.substr(equals + 3);
        if (!list)
            data.names[spec] = value;
        else
            for (std::string const& item : Split(value, ','))
                data.lists[spec].push_back(Number(item));
    }
    return data;
}
}  // namespace GlyphFixtures

#endif
