/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEDUNGEONNAMES_H
#define PLAYERBOTS_BRIDGEDUNGEONNAMES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "BridgeIntentEffect.h"
#include "BridgeNames.h"
#include "BridgeTexts.h"

// Which dungeon of the catalogue a person means by a name (groups-3 GC10, group_aim): the finder's name, a part of it,
// or what players call it. Plain data and no game type; a command path, never per tick.
// tests/bridge-dungeon-names-selftest.cpp checks it
namespace PlayerbotBridge
{
// One dungeon or wing of the catalogue: its finder id, its map and the finder's name ("Dire Maul - East")
struct DungeonName
{
    uint32_t Id = 0;
    uint32_t Map = 0;
    std::string Name;
};

// The one dungeon meant, or the map of which several wings are; both 0: none
struct DungeonMeant
{
    uint32_t Id = 0;
    uint32_t WingsOf = 0;

    bool Any() const { return Id || WingsOf; }
};

// What players call a dungeon where the finder's name does not hold it, by NameKey, and the finder ids it means. The
// words of upstream's playerbots_dungeon_suggestion_definition slugs (so "dm" is the Deadmines), and the usual others
struct DungeonShort
{
    std::string_view Key;
    std::array<uint32_t, 4> Ids;
};
constexpr DungeonShort DUNGEON_SHORTS[] = {{"rfc", {4}},
                                           {"dm", {6}},
                                           {"vc", {6}},
                                           {"wc", {1}},
                                           {"sfk", {8}},
                                           {"bfd", {10}},
                                           {"stocks", {12}},
                                           {"stockades", {12}},
                                           {"gnomer", {14}},
                                           {"rfk", {16}},
                                           {"rfd", {20}},
                                           {"sm", {18, 163, 164, 165}},
                                           {"smgy", {18}},
                                           {"smgraveyard", {18}},
                                           {"smlib", {165}},
                                           {"smlibrary", {165}},
                                           {"smarm", {163}},
                                           {"smarmory", {163}},
                                           {"smcath", {164}},
                                           {"smcathedral", {164}},
                                           {"ulda", {22}},
                                           {"zf", {24}},
                                           {"mara", {26, 272, 273}},
                                           {"st", {28}},
                                           {"templeofatalhakkar", {28}},
                                           {"brd", {30, 276}},
                                           {"lbrs", {32}},
                                           {"dme", {34}},
                                           {"dmeast", {34}},
                                           {"dmw", {36}},
                                           {"dmwest", {36}},
                                           {"dmn", {38}},
                                           {"dmnorth", {38}},
                                           {"scholo", {2}},
                                           {"strat", {40, 274}},
                                           {"stratlive", {40}},
                                           {"stratud", {274}},
                                           {"stratundead", {274}}};

// A part of a finder's name means it only from this many letters on
constexpr std::size_t MIN_DUNGEON_PART = 5;

// A name of players, then the finder's whole name, then a part of one. Wings of one map are the map's; a part that
// several maps share means nothing
inline DungeonMeant DungeonOf(std::string_view text, std::span<DungeonName const> dungeons)
{
    std::string key = NameKey(text);
    if (key.starts_with("the"))
        key.erase(0, 3);
    if (key.empty())
        return {};

    std::vector<DungeonName const*> found;
    auto const collect = [&found, dungeons](auto&& means)
    {
        if (found.empty())
            for (DungeonName const& dungeon : dungeons)
                if (means(dungeon))
                    found.push_back(&dungeon);
    };
    for (DungeonShort const& row : DUNGEON_SHORTS)
        if (row.Key == key)
            collect([&row](DungeonName const& dungeon)
                    { return std::find(row.Ids.begin(), row.Ids.end(), dungeon.Id) != row.Ids.end(); });
    collect([&key](DungeonName const& dungeon) { return NameKey(dungeon.Name) == key; });
    if (key.size() >= MIN_DUNGEON_PART)
        collect([&key](DungeonName const& dungeon) { return NameKey(dungeon.Name).find(key) != std::string::npos; });

    if (found.empty())
        return {};
    if (found.size() == 1)
        return {found.front()->Id, 0};
    uint32_t const map = found.front()->Map;
    bool const oneMap =
        std::all_of(found.begin(), found.end(), [map](DungeonName const* dungeon) { return dungeon->Map == map; });
    return {0, oneMap ? map : 0};
}

// Whether a land in the open world bears the name of the finder's dungeon (groups-3 GC20): the whole name, a wing's
// without its wing ("Dire Maul" of "Dire Maul - East"), either with or without "The"
inline bool NamesDungeon(std::string_view land, std::string_view finder)
{
    auto const key = [](std::string_view name)
    {
        std::string out = NameKey(name);
        if (out.starts_with("the"))
            out.erase(0, 3);
        return out;
    };
    std::string const wanted = key(land);
    return !wanted.empty() && wanted == key(finder.substr(0, finder.find(" - ")));
}

// What group_aim's parameter means: the word questing, a quest of the bot's log or a dungeon; none of them: unknown
struct AimMeant
{
    bool Questing = false;
    uint32_t Quest = 0;
    DungeonMeant Dungeon;
};

// A quest's whole title comes before a dungeon, a dungeon before a part of a title
inline AimMeant AimOfName(std::string_view text, std::span<NameCandidate const> log,
                          std::span<DungeonName const> dungeons)
{
    AimMeant meant;
    if (NameKey(text) == NameKey(BridgeTexts::Acts::GROUP_AIM_QUESTING))
    {
        meant.Questing = true;
        return meant;
    }
    NameResult const quest = ResolveName(text, log);
    if (quest.Kind != NameMatch::Exact)
        meant.Dungeon = DungeonOf(text, dungeons);
    if (quest.Kind != NameMatch::None && !meant.Dungeon.Any())
        meant.Quest = static_cast<uint32_t>(log[quest.Index].Id);
    return meant;
}

// The refusal that asks back by naming a map's wings: one word on the wire (which_wing), a sentence per map
struct DungeonWingsRow
{
    uint32_t Map;
    Refusal Code;
    char const* Sentence;
};
constexpr DungeonWingsRow DUNGEON_WINGS[] = {
    {189, Refusal::WingsMonastery, BridgeTexts::Refusals::WINGS_MONASTERY},
    {230, Refusal::WingsBlackrockDepths, BridgeTexts::Refusals::WINGS_BLACKROCK_DEPTHS},
    {329, Refusal::WingsStratholme, BridgeTexts::Refusals::WINGS_STRATHOLME},
    {349, Refusal::WingsMaraudon, BridgeTexts::Refusals::WINGS_MARAUDON},
    {429, Refusal::WingsDireMaul, BridgeTexts::Refusals::WINGS_DIRE_MAUL}};

// UnknownName for a map without a row
constexpr Refusal WingsRefusal(uint32_t map)
{
    for (DungeonWingsRow const& row : DUNGEON_WINGS)
        if (row.Map == map)
            return row.Code;

    return Refusal::UnknownName;
}
}  // namespace PlayerbotBridge

#endif
