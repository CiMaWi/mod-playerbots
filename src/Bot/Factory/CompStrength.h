/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMPSTRENGTH_H
#define _PLAYERBOT_COMPSTRENGTH_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

// How strong an arena line-up is, learned from fast test matches: one number for each spec and one for each two specs
// together, in log odds. The hub's tools/comp-fit.js writes the file (format 2) and its header describes it. A team's
// strength is the sum of its numbers. Pure: tests/comp-strength-selftest.cpp runs the same code.
namespace CompStrength
{
constexpr std::uint32_t Format = 2;
constexpr std::size_t MaxDepth = 8;
// A larger number than this is a fault of the file (log odds; the strongest specs are near 1)
constexpr double MaxEffect = 10.0;

struct SizeTable
{
    std::uint32_t Matches = 0;
    std::unordered_map<std::string, float> Specs;  // "class/spec" in lower case
    std::unordered_map<std::string, float> Pairs;  // the two names in alphabetical order, with "+" between them
};

struct Table
{
    std::uint32_t LevelCap = 0;
    std::string Build;
    std::string GeneratedAt;
    std::map<std::uint32_t, SizeTable> Sizes;  // by team size: 2, 3, 5
};

namespace Detail
{
// Reads JSON objects, arrays, strings and numbers and gives each value with its path of keys (arrays add none)
template <typename Sink>
class Reader
{
public:
    Reader(std::string const& text, Sink& sink) : _text(text), _sink(sink) {}

    bool Read() { return Value() && (Skip(), _at == _text.size()); }
    std::size_t At() const { return _at; }

private:
    void Skip()
    {
        while (_at < _text.size() && std::string(" \t\r\n").find(_text[_at]) != std::string::npos)
            ++_at;
    }

    bool Take(char c)
    {
        Skip();
        if (_at >= _text.size() || _text[_at] != c)
            return false;

        ++_at;
        return true;
    }

    // The file has no escapes: names, dates and build ids
    bool String(std::string& out)
    {
        if (!Take('"'))
            return false;

        std::size_t const end = _text.find('"', _at);
        if (end == std::string::npos)
            return false;

        out = _text.substr(_at, end - _at);
        _at = end + 1;
        return out.find('\\') == std::string::npos;
    }

    bool Value()
    {
        Skip();
        if (_at >= _text.size())
            return false;

        char const c = _text[_at];
        if (c == '{' || c == '[')
            return List(c == '{');

        if (c == '"')
        {
            std::string text;
            return String(text) && _sink(_path, 0.0, text);
        }

        char const* start = _text.c_str() + _at;
        char* end = nullptr;
        double const number = std::strtod(start, &end);
        if (end == start || !std::isfinite(number))
            return false;

        _at += static_cast<std::size_t>(end - start);
        return _sink(_path, number, std::string());
    }

    bool List(bool object)
    {
        ++_at;
        if (++_depth > MaxDepth)
            return false;

        char const close = object ? '}' : ']';
        for (bool first = true; !Take(close); first = false)
        {
            if (!first && !Take(','))
                return false;

            std::string key;
            if (object && (!String(key) || !Take(':')))
                return false;

            if (object)
                _path.push_back(key);

            if (!Value())
                return false;

            if (object)
                _path.pop_back();
        }

        --_depth;
        return true;
    }

    std::string const& _text;
    Sink& _sink;
    std::size_t _at = 0;
    std::size_t _depth = 0;
    std::vector<std::string> _path;
};
}  // namespace Detail

inline std::string PairKey(std::string const& a, std::string const& b) { return a < b ? a + "+" + b : b + "+" + a; }

// False with the reason in error; the table is filled only on success
inline bool Parse(std::string const& text, Table& out, std::string& error)
{
    Table table;
    double format = 0.0;
    SizeTable* size = nullptr;
    auto const sink = [&](std::vector<std::string> const& path, double number, std::string const& value)
    {
        if (path.size() == 1)
        {
            if (path[0] == "format")
                format = number;
            else if (path[0] == "levelCap" && number >= 0.0 && number <= 255.0)
                table.LevelCap = static_cast<std::uint32_t>(number);
            else if (path[0] == "build")
                table.Build = value;
            else if (path[0] == "generatedAt")
                table.GeneratedAt = value;

            return true;
        }

        if (path.size() < 2 || path[0] != "sizes")
            return true;

        if (path.size() == 2 && path[1] == "size")
        {
            if (number != 2.0 && number != 3.0 && number != 5.0)
                return false;

            size = &table.Sizes[static_cast<std::uint32_t>(number)];
            return true;
        }

        if (!size)
            return false;

        if (path.size() == 2 && path[1] == "matches" && number >= 0.0 && number <= 1e9)
            size->Matches = static_cast<std::uint32_t>(number);

        if (path.size() == 3 && (path[1] == "specs" || path[1] == "pairs"))
        {
            if (!value.empty() || std::fabs(number) > MaxEffect)
                return false;

            (path[1] == "specs" ? size->Specs : size->Pairs)[path[2]] = static_cast<float>(number);
        }

        return true;
    };

    Detail::Reader<decltype(sink) const> reader(text, sink);
    if (!reader.Read())
    {
        error = "not readable at byte " + std::to_string(reader.At());
        return false;
    }

    if (format != Format)
    {
        error = "not of format " + std::to_string(Format);
        return false;
    }

    if (table.Sizes.empty())
    {
        error = "no team size in it";
        return false;
    }

    out = std::move(table);
    return true;
}

// A spec's own number. A class alone ("mage", its spec not known) counts as the mean of its specs, an unknown name as
// an average spec: 0
inline float SpecStrength(SizeTable const& table, std::string const& entry)
{
    auto const it = table.Specs.find(entry);
    if (it != table.Specs.end())
        return it->second;

    if (entry.empty() || entry.find('/') != std::string::npos)
        return 0.0f;

    float sum = 0.0f;
    std::uint32_t count = 0;
    for (auto const& [name, value] : table.Specs)
    {
        if (name.compare(0, entry.size() + 1, entry + "/") == 0)
        {
            sum += value;
            ++count;
        }
    }

    return count ? sum / static_cast<float>(count) : 0.0f;
}

inline float PairStrength(SizeTable const& table, std::string const& a, std::string const& b)
{
    auto const it = table.Pairs.find(PairKey(a, b));
    return it != table.Pairs.end() ? it->second : 0.0f;
}

// What a candidate adds to a team of this size beside its other members. More members than places: any of them may
// play, so each partner counts by its share of the matches
inline float AddedStrength(SizeTable const& table, std::uint32_t teamSize, std::vector<std::string> const& members,
                           std::string const& candidate)
{
    float pairs = 0.0f;
    for (std::string const& member : members)
        pairs += PairStrength(table, candidate, member);

    std::size_t const places = teamSize > 1 ? teamSize - 1 : 0;
    if (members.size() > places)
        pairs *= static_cast<float>(places) / static_cast<float>(members.size());

    return SpecStrength(table, candidate) + pairs;
}

// The strength of a whole line-up
inline float Strength(SizeTable const& table, std::vector<std::string> const& entries)
{
    float sum = 0.0f;
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        sum += SpecStrength(table, entries[i]);
        for (std::size_t j = i + 1; j < entries.size(); ++j)
            sum += PairStrength(table, entries[i], entries[j]);
    }

    return sum;
}

// A strength as the chance to beat a team that is weaker by it: 0.5 at 0
inline float Chance(float strength) { return 1.0f / (1.0f + std::exp(-strength)); }
}  // namespace CompStrength

#endif
