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
#include <cstdlib>
#include <istream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <vector>

// The set state a forced battleground starts from (test bench VT15b), read from a text file with one fact per line;
// '#' starts a comment, the map comes first. Side A is the alliance, side B the horde; a bot is its side and its number
// in the roster (1..).
//   map ws|ab|ey|av|ic
//   left <seconds>                 until the match ends by the clock (ws)
//   score A|B <n>
//   carrier A|B <number>           this bot carries a flag: the other side's (ws), the one there is (ey)
//   node <name> A|B [<seconds>]    a place and its holder (not ws); the names are in MAPS. With seconds (av, ic) its
//                                  time still runs for that side; a tower that has turned is a burnt one
//   gate <name>                    broken (ic)
//   bot A|B <number> <x> <y> <z> <o> [ghost]   with ghost the bot is killed and released, and its ghost is put there
// Plain C++, no game code: tests/bg-start-selftest.cpp.
namespace BgStart
{
// In the order of the core's BG_AB_BattlegroundNodes
constexpr std::array<char const*, 5> ARATHI_NODES = {"stables", "blacksmith", "farm", "lumbermill", "goldmine"};
// In the order of the core's BattlegroundEYPoints
constexpr std::array<char const*, 4> EYE_NODES = {"felreaver", "bloodelf", "draenei", "magetower"};
// In the order of the core's BG_AV_Nodes
constexpr std::array<char const*, 15> ALTERAC_NODES = {
    "aidstation",        "stormpike",     "stonehearth",    "snowfall",       "iceblood",
    "frostwolf",         "reliefhut",     "dunbaldarsouth", "dunbaldarnorth", "icewing",
    "stonehearthbunker", "icebloodtower", "towerpoint",     "frostwolfeast",  "frostwolfwest"};
// In the order of the core's ICNodePointType
constexpr std::array<char const*, 7> ISLE_NODES = {"refinery", "quarry",       "docks",    "hangar",
                                                   "workshop", "alliancekeep", "hordekeep"};
// In the order of the core's gate objects, the alliance's three first
constexpr std::array<char const*, 6> ISLE_GATES = {"alliancewest", "allianceeast", "alliancefront",
                                                   "hordefront",   "hordeeast",    "hordewest"};
constexpr std::size_t MOST_NODES = ALTERAC_NODES.size();
constexpr std::uint32_t LONGEST_ASSAULT = 300;

// What a map's state can say
struct MapForm
{
    char const* Key;
    std::span<char const* const> Nodes;
    std::span<char const* const> Gates;
    int Flags;
    bool Assaults;            // a place's time can still run
    std::uint32_t MostScore;  // the highest that does not end the match
};

constexpr std::array<MapForm, 5> MAPS = {{{"ws", {}, {}, 2, false, 2},
                                          {"ab", ARATHI_NODES, {}, 0, false, 1599},
                                          {"ey", EYE_NODES, {}, 1, false, 1599},
                                          {"av", ALTERAC_NODES, {}, 0, true, 600},
                                          {"ic", ISLE_NODES, ISLE_GATES, 0, true, 300}}};
constexpr std::size_t SIDE_COUNT = 2;
constexpr int MAX_ROSTER = 40;
constexpr int LONGEST_SECONDS = 1500;  // of Warsong, from the opening of the gates

struct Place
{
    std::size_t Side = 0;
    std::size_t Index = 0;  // from 0
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
    bool Ghost = false;
};

struct State
{
    std::string Map;
    std::optional<std::uint32_t> LeftSeconds;
    std::array<std::optional<std::uint32_t>, SIDE_COUNT> Score;
    // Per side: who of it carries a flag (index from 0)
    std::array<std::optional<std::size_t>, SIDE_COUNT> Carrier;
    std::array<std::optional<std::size_t>, MOST_NODES> NodeSide;
    std::array<std::uint32_t, MOST_NODES> NodeSeconds = {};  // until it is that side's; 0: it is
    std::vector<std::size_t> Gates;
    std::vector<Place> Places;
    // Each with its line's number; a state with faults is not to be used
    std::vector<std::string> Faults;
};

inline MapForm const* FindMap(std::string const& key)
{
    for (MapForm const& map : MAPS)
    {
        if (key == map.Key)
            return &map;
    }

    return nullptr;
}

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
        return static_cast<bool>(line >> state.Map) && FindMap(state.Map);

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
        MapForm const* const map = FindMap(state.Map);
        if (!map || !(line >> word >> side) || !SideOf(side))
            return false;

        for (std::size_t node = 0; node < map->Nodes.size(); ++node)
        {
            if (word != map->Nodes[node])
                continue;

            state.NodeSide[node] = SideOf(side);
            std::string seconds;
            if (!(line >> seconds))
                return true;

            state.NodeSeconds[node] = static_cast<std::uint32_t>(std::strtoul(seconds.c_str(), nullptr, 10));
            return map->Assaults && state.NodeSeconds[node] && state.NodeSeconds[node] <= LONGEST_ASSAULT;
        }

        return false;
    }

    if (key == "gate")
    {
        MapForm const* const map = FindMap(state.Map);
        if (!map || !(line >> word))
            return false;

        for (std::size_t gate = 0; gate < map->Gates.size(); ++gate)
        {
            if (word == map->Gates[gate])
            {
                state.Gates.push_back(gate);
                return true;
            }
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

    if (key == "carrier")
    {
        state.Carrier[*side] = static_cast<std::size_t>(number - 1);
        return true;
    }

    if (key != "bot")
        return false;

    Place place{.Side = *side, .Index = static_cast<std::size_t>(number - 1)};
    if (!(line >> place.X >> place.Y >> place.Z >> place.O))
        return false;

    std::string last;
    if (line >> last)
    {
        if (last != "ghost")
            return false;

        place.Ghost = true;
    }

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
        bool const isRead = ReadLine(line, key, state);
        line.clear();
        if (!isRead || (line >> rest))
            state.Faults.push_back("line " + std::to_string(number) + ": " + text);
    }

    MapForm const* const map = FindMap(state.Map);
    if (!map)
    {
        state.Faults.push_back("no map");
        return state;
    }

    for (std::optional<std::uint32_t> const& score : state.Score)
    {
        if (score && *score > map->MostScore)
            state.Faults.push_back("a score that ends the match");
    }

    for (std::optional<std::uint32_t> const& score : state.Score)
    {
        if (score && !*score && map->Assaults)
            state.Faults.push_back("a side without reinforcements has lost");
    }

    // At the end the last to capture wins a tie, and nobody captured here
    if (state.Map == "ws" && state.Score[0].value_or(0) && state.Score[0] == state.Score[1])
        state.Faults.push_back("a tie above 0 needs a last capture");

    if (state.Carrier[0].has_value() + state.Carrier[1].has_value() > map->Flags)
        state.Faults.push_back("more carriers than flags");

    if (state.Map != "ws" && state.LeftSeconds)
        state.Faults.push_back("a clock on a map without one");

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
