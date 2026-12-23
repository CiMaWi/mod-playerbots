/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BGSTARTSTATE_H
#define _PLAYERBOT_BGSTARTSTATE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

// The set state a forced battleground starts from (test bench VT15b), read from a text file with one fact per line;
// '#' starts a comment. Side A is the alliance, side B the horde; a bot is its side and its number in the roster (1..).
//   map ws|ab
//   left <seconds>                 until the match ends by the clock (ws)
//   score A|B <n>
//   flag A|B <number>              that side's flag is carried by this bot of the other side (ws)
//   node <name> A|B                a place and its holder (ab); the names are in NODE_NAMES
//   bot A|B <number> <x> <y> <z> <o>
// Plain C++, no game code: tests/bg-start-selftest.cpp.
namespace BgStart
{
// In the order of the core's BG_AB_BattlegroundNodes
constexpr std::array<char const*, 5> NODE_NAMES = {"stables", "blacksmith", "farm", "lumbermill", "goldmine"};
constexpr std::size_t SIDE_COUNT = 2;
constexpr int MAX_ROSTER = 40;
constexpr int LONGEST_SECONDS = 1500;  // of Warsong, from the opening of the gates
// The highest score that does not end the match
constexpr std::uint32_t MOST_CAPTURES = 2;
constexpr std::uint32_t MOST_RESOURCES = 1599;

struct Place
{
    std::size_t Side = 0;
    std::size_t Index = 0;  // from 0
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
};

struct State
{
    std::string Map;
    std::optional<std::uint32_t> LeftSeconds;
    std::array<std::optional<std::uint32_t>, SIDE_COUNT> Score;
    // Per side: who of the other side carries its flag (index from 0)
    std::array<std::optional<std::size_t>, SIDE_COUNT> Carrier;
    std::array<std::optional<std::size_t>, NODE_NAMES.size()> NodeSide;
    std::vector<Place> Places;
    // Each with its line's number; a state with faults is not to be used
    std::vector<std::string> Faults;
};

inline std::optional<std::size_t> SideOf(std::string const& word)
{
    if (word == "A")
        return 0;

    if (word == "B")
        return 1;

    return std::nullopt;
}

// One line into the state; false: it says nothing known
inline bool ReadLine(std::istringstream& line, std::string const& key, State& state)
{
    std::string word;
    if (key == "map")
        return static_cast<bool>(line >> state.Map) && (state.Map == "ws" || state.Map == "ab");

    if (key == "left")
    {
        int seconds = 0;
        if (!(line >> seconds) || seconds < 1 || seconds > LONGEST_SECONDS)
            return false;

        state.LeftSeconds = static_cast<std::uint32_t>(seconds);
        return true;
    }

    if (key == "node")
    {
        std::string side;
        if (!(line >> word >> side) || !SideOf(side))
            return false;

        for (std::size_t node = 0; node < NODE_NAMES.size(); ++node)
        {
            if (word != NODE_NAMES[node])
                continue;

            state.NodeSide[node] = SideOf(side);
            return true;
        }

        return false;
    }

    int number = 0;
    if (!(line >> word >> number) || number < 0)
        return false;

    std::optional<std::size_t> const side = SideOf(word);
    if (!side)
        return false;

    if (key == "score")
    {
        state.Score[*side] = static_cast<std::uint32_t>(number);
        return true;
    }

    if (!number || number > MAX_ROSTER)
        return false;

    if (key == "flag")
    {
        state.Carrier[*side] = static_cast<std::size_t>(number - 1);
        return true;
    }

    if (key != "bot")
        return false;

    Place place{.Side = *side, .Index = static_cast<std::size_t>(number - 1)};
    if (!(line >> place.X >> place.Y >> place.Z >> place.O))
        return false;

    state.Places.push_back(place);
    return true;
}

inline State Parse(std::istream& in)
{
    State state;
    std::string text;
    for (std::size_t number = 1; std::getline(in, text); ++number)
    {
        std::istringstream line(text.substr(0, text.find('#')));
        std::string key;
        if (!(line >> key))
            continue;

        std::string rest;
        if (!ReadLine(line, key, state) || (line >> rest))
            state.Faults.push_back("line " + std::to_string(number) + ": " + text);
    }

    if (state.Map.empty())
        state.Faults.push_back("no map");

    for (std::optional<std::size_t> const& node : state.NodeSide)
    {
        if (node && state.Map != "ab")
            state.Faults.push_back("a node on a map without nodes");
    }

    for (std::optional<std::uint32_t> const& score : state.Score)
    {
        if (score && *score > (state.Map == "ws" ? MOST_CAPTURES : MOST_RESOURCES))
            state.Faults.push_back("a score that ends the match");
    }

    // At the end the last to capture wins a tie, and nobody captured here
    if (state.Map == "ws" && state.Score[0].value_or(0) && state.Score[0] == state.Score[1])
        state.Faults.push_back("a tie above 0 needs a last capture");

    if (state.Map != "ws" && (state.Carrier[0] || state.Carrier[1] || state.LeftSeconds))
        state.Faults.push_back("a carrier or a clock on a map without flags");

    return state;
}

// Every bot the state names is in a roster of this size
inline bool Fits(State const& state, std::size_t roster)
{
    for (std::optional<std::size_t> const& carrier : state.Carrier)
    {
        if (carrier && *carrier >= roster)
            return false;
    }

    for (Place const& place : state.Places)
    {
        if (place.Index >= roster)
            return false;
    }

    return true;
}

// A state's name is a file's name: a-z, 0-9 and -
inline bool IsName(std::string const& name)
{
    return !name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
}
}  // namespace BgStart

#endif
