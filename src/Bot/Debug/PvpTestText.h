/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTTEXT_H
#define _PLAYERBOT_PVPTESTTEXT_H

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

// level= of a match (test bench VT8): one level or lo-hi; 0/0 = not given, the server's level cap
struct PvpTestLevels
{
    std::uint8_t Min = 0;
    std::uint8_t Max = 0;
};

// Text helpers of the PvP harness, game-free
namespace PvpTestUtil
{
inline std::string ToLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

inline std::string Trim(std::string const& text)
{
    size_t const first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return "";

    size_t const last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

// Splits at a separator; the parts are trimmed and empty ones dropped
inline std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, separator))
    {
        part = Trim(part);
        if (!part.empty())
            parts.push_back(part);
    }

    return parts;
}

// "19" or "20-24": levels from 1 to 255, lo not above hi
inline bool ParseLevels(std::string const& text, PvpTestLevels& levels)
{
    size_t const dash = text.find('-');
    std::string const parts[2] = {text.substr(0, dash), dash == std::string::npos ? text : text.substr(dash + 1)};
    unsigned values[2] = {0, 0};
    for (size_t index = 0; index < 2; ++index)
    {
        if (parts[index].empty() || parts[index].size() > 3 ||
            !std::all_of(parts[index].begin(), parts[index].end(), [](unsigned char c) { return std::isdigit(c); }))
            return false;

        values[index] = static_cast<unsigned>(std::stoul(parts[index]));
    }

    if (!values[0] || values[1] > 255 || values[0] > values[1])
        return false;

    levels = {static_cast<std::uint8_t>(values[0]), static_cast<std::uint8_t>(values[1])};
    return true;
}

inline std::string LevelsText(PvpTestLevels const& levels)
{
    std::string const low = std::to_string(levels.Min);
    return levels.Min == levels.Max ? low : low + "-" + std::to_string(levels.Max);
}
}  // namespace PvpTestUtil

#endif
