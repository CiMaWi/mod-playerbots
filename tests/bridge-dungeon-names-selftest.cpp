/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the dungeon a person names (groups-3 GC10, BridgeDungeonNames.h) over the 28 finder names of the
// catalogue (LFGDungeons.dbc). By rule: a finder's name means its own dungeon, however it is written; every short name
// means a dungeon of the catalogue; several wings are always one map's, and the refusal of that map names each of
// them. By name: what players say, and what stays a quest's title.
// Build (Git Bash, module root, inside vcvars64): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot
// tests/bridge-dungeon-names-selftest.cpp
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "BridgeDungeonNames.h"

using namespace PlayerbotBridge;

namespace
{
int checks = 0;
int failed = 0;

void Check(bool value, std::string const& label)
{
    ++checks;
    if (!value)
    {
        ++failed;
        std::printf("FAIL %s\n", label.c_str());
    }
}

std::vector<DungeonName> const FINDER = {{1, 43, "Wailing Caverns"},
                                         {2, 289, "Scholomance"},
                                         {4, 389, "Ragefire Chasm"},
                                         {6, 36, "Deadmines"},
                                         {8, 33, "Shadowfang Keep"},
                                         {10, 48, "Blackfathom Deeps"},
                                         {12, 34, "Stormwind Stockade"},
                                         {14, 90, "Gnomeregan"},
                                         {16, 47, "Razorfen Kraul"},
                                         {18, 189, "Scarlet Monastery - Graveyard"},
                                         {20, 129, "Razorfen Downs"},
                                         {22, 70, "Uldaman"},
                                         {24, 209, "Zul'Farrak"},
                                         {26, 349, "Maraudon - Orange Crystals"},
                                         {28, 109, "Sunken Temple"},
                                         {30, 230, "Blackrock Depths - Prison"},
                                         {32, 229, "Lower Blackrock Spire"},
                                         {34, 429, "Dire Maul - East"},
                                         {36, 429, "Dire Maul - West"},
                                         {38, 429, "Dire Maul - North"},
                                         {40, 329, "Stratholme - Main Gate"},
                                         {163, 189, "Scarlet Monastery - Armory"},
                                         {164, 189, "Scarlet Monastery - Cathedral"},
                                         {165, 189, "Scarlet Monastery - Library"},
                                         {272, 349, "Maraudon - Purple Crystals"},
                                         {273, 349, "Maraudon - Pristine Waters"},
                                         {274, 329, "Stratholme - Service Entrance"},
                                         {276, 230, "Blackrock Depths - Upper City"}};

DungeonMeant Of(std::string const& text) { return DungeonOf(text, FINDER); }

void EveryName()
{
    std::map<uint32_t, std::vector<std::string>> wings;
    for (DungeonName const& dungeon : FINDER)
    {
        std::size_t const dash = dungeon.Name.find(" - ");
        std::string lower = dungeon.Name;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (std::string const& said : {dungeon.Name, lower, "the " + dungeon.Name})
            Check(Of(said).Id == dungeon.Id && !Of(said).WingsOf, "a finder's name is its dungeon: " + said);
        if (dash == std::string::npos)
            continue;
        std::string const place = dungeon.Name.substr(0, dash);
        wings[dungeon.Map].push_back(dungeon.Name.substr(dash + 3));
        Check(Of(place + " " + wings[dungeon.Map].back()).Id == dungeon.Id, "place and wing: " + dungeon.Name);
        Check(!Of(place).Id && Of(place).WingsOf == dungeon.Map, "a place of wings asks back: " + place);
    }

    std::set<Refusal> codes;
    for (auto const& [map, names] : wings)
    {
        auto const row = std::find_if(std::begin(DUNGEON_WINGS), std::end(DUNGEON_WINGS),
                                      [&map](DungeonWingsRow const& entry) { return entry.Map == map; });
        Check(row != std::end(DUNGEON_WINGS), "a map of wings has its refusal: " + std::to_string(map));
        if (row == std::end(DUNGEON_WINGS))
            continue;
        Check(WingsRefusal(map) == row->Code && codes.insert(row->Code).second, "each map its own refusal");
        for (std::string const& name : names)
            Check(std::string(row->Sentence).find(name) != std::string::npos, "the refusal names the wing " + name);
    }
    Check(codes.size() == std::size(DUNGEON_WINGS), "no refusal without a map of wings");
    Check(WingsRefusal(36) == Refusal::UnknownName, "a map without wings asks nothing back");
}

void EveryShort()
{
    std::set<uint32_t> meant;
    std::set<std::string_view> keys;
    for (DungeonShort const& row : DUNGEON_SHORTS)
    {
        std::string const key(row.Key);
        Check(NameKey(key) == key && keys.insert(row.Key).second, "a short name is one key: " + key);
        for (uint32_t const id : row.Ids)
        {
            bool const known = !id || std::any_of(FINDER.begin(), FINDER.end(),
                                                  [id](DungeonName const& dungeon) { return dungeon.Id == id; });
            Check(known, "a short name means the catalogue's: " + key);
            if (id)
                meant.insert(id);
        }
        bool const several = row.Ids[1] != 0;
        Check(Of(key).Any() && (several ? Of(key).WingsOf != 0 && !Of(key).Id : Of(key).Id == row.Ids[0]),
              "a short name is understood: " + key);
    }
    Check(meant.size() == FINDER.size(), "every dungeon has a short name");
}

void Said()
{
    struct Row
    {
        char const* text;
        uint32_t id;
        uint32_t wingsOf;
    };
    for (Row const& row : std::vector<Row>{{"RFC", 4, 0},
                                           {"Ragefire", 4, 0},
                                           {"the Stockade", 12, 0},
                                           {"DM", 6, 0},
                                           {"DM: West", 36, 0},
                                           {"SM Lib", 165, 0},
                                           {"Cathedral", 164, 0},
                                           {"SM", 0, 189},
                                           {"Dire Maul", 0, 429},
                                           {"strat", 0, 329},
                                           {"Stratholme", 0, 329},
                                           {"Blackrock Spire", 32, 0},
                                           {"Razorfen", 0, 0},
                                           {"Blackrock", 0, 0},
                                           {"gate", 0, 0},
                                           {"Karazhan", 0, 0},
                                           {"Uldaman Reagent Run", 0, 0},
                                           {"the", 0, 0},
                                           {"", 0, 0}})
        Check(Of(row.text).Id == row.id && Of(row.text).WingsOf == row.wingsOf,
              std::string("said: \"") + row.text + "\"");

    // A wing the catalogue does not hold is not asked for: the other one is meant
    std::vector<DungeonName> const one = {{40, 329, "Stratholme - Main Gate"}};
    Check(DungeonOf("strat", one).Id == 40 && !DungeonOf("SM", one).Any(), "only the catalogue's own wings count");
}

void Lands()
{
    Check(NamesDungeon("Gnomeregan", "Gnomeregan") && NamesDungeon("The Deadmines", "Deadmines"), "a land's own name");
    Check(NamesDungeon("Dire Maul", "Dire Maul - East"), "a land of several wings");
    Check(!NamesDungeon("The Dark Portal", "Opening of the Dark Portal") &&
              !NamesDungeon("Blackrock Mountain", "Blackrock Depths"),
          "a part of a name is no dungeon");
    Check(!NamesDungeon("", "Gnomeregan") && !NamesDungeon("Dun Morogh", "Gnomeregan"), "another land or none");
}

void Aims()
{
    std::vector<NameCandidate> const log = {
        {"Uldaman Reagent Run", 2202, 0.0f}, {"Deadmines", 77, 0.0f}, {"Wanted:  \"Hogger\"", 176, 0.0f}};
    auto const aim = [&log](char const* text) { return AimOfName(text, log, FINDER); };
    Check(aim("questing").Questing && !aim("questing").Quest && !aim("questing").Dungeon.Any(), "the word questing");
    Check(aim("Questing").Questing && aim("QUESTING").Questing, "the word questing in any case");
    Check(aim("Wanted: Hogger").Quest == 176 && aim("hogger").Quest == 176, "a quest by title or a part of it");
    Check(aim("Deadmines").Quest == 77 && !aim("Deadmines").Dungeon.Any(), "a quest's whole title comes first");
    Check(aim("Uldaman").Dungeon.Id == 22 && !aim("Uldaman").Quest, "a dungeon comes before a part of a title");
    Check(aim("Uldaman Reagent Run").Quest == 2202, "the title that holds a dungeon's name is the quest");
    Check(aim("Scarlet Monastery").Dungeon.WingsOf == 189 && !aim("Scarlet Monastery").Quest, "wings ask back");
    AimMeant const nothing = aim("Karazhan");
    Check(!nothing.Questing && !nothing.Quest && !nothing.Dungeon.Any(), "an unknown name is nothing");
}
}  // namespace

int main()
{
    EveryName();
    EveryShort();
    Said();
    Lands();
    Aims();
    std::printf("bridge-dungeon-names: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
