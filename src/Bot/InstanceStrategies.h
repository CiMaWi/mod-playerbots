/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_INSTANCESTRATEGIES_H
#define PLAYERBOTS_INSTANCESTRATEGIES_H

#include <optional>
#include <string_view>

#include "Define.h"

// The strategy of each dungeon and raid that has one: a bot gets it at its entry (PlayerbotAI::ApplyInstanceStrategies)
namespace InstanceStrategies
{
struct Entry
{
    uint32 Map;
    std::string_view Name;
};

inline constexpr Entry ENTRIES[] = {
    {249, "onyxia"},       // Onyxia's Lair
    {309, "zulgurub"},     // Zul'Gurub
    {349, "maraudon"},     // Maraudon
    {409, "moltencore"},   // Molten Core
    {469, "bwl"},          // Blackwing Lair
    {509, "aq20"},         // Ruins of Ahn'Qiraj
    {531, "aq40"},         // Temple of Ahn'Qiraj
    {532, "karazhan"},     // Karazhan
    {533, "naxx"},         // Naxxramas
    {534, "hyjal"},        // The Battle for Mount Hyjal (Hyjal Summit)
    {543, "tbc-ramp"},     // Hellfire Citadel: Hellfire Ramparts
    {544, "magtheridon"},  // Magtheridon's Lair
    {546, "tbc-ub"},       // Coilfang Reservoir: The Underbog
    {548, "ssc"},          // Serpentshrine Cavern
    {550, "tempestkeep"},  // Tempest Keep: The Eye
    {554, "tbc-mech"},     // Tempest Keep: The Mechanar
    {556, "tbc-seth"},     // Auchindoun: Sethekk Halls
    {558, "tbc-ac"},       // Auchindoun: Auchenai Crypts
    {564, "blacktemple"},  // Black Temple
    {565, "gruulslair"},   // Gruul's Lair
    {568, "zulaman"},      // Zul'Aman
    {574, "wotlk-uk"},     // Utgarde Keep
    {575, "wotlk-up"},     // Utgarde Pinnacle
    {576, "wotlk-nex"},    // The Nexus
    {578, "wotlk-occ"},    // The Oculus
    {580, "sunwell"},      // Sunwell Plateau
    {585, "tbc-mgt"},      // Magisters' Terrace
    {595, "wotlk-cos"},    // The Culling of Stratholme
    {599, "wotlk-hos"},    // Halls of Stone
    {600, "wotlk-dtk"},    // Drak'Tharon Keep
    {601, "wotlk-an"},     // Azjol-Nerub
    {602, "wotlk-hol"},    // Halls of Lightning
    {603, "ulduar"},       // Ulduar
    {604, "wotlk-gd"},     // Gundrak
    {608, "wotlk-vh"},     // Violet Hold
    {615, "wotlk-os"},     // Obsidian Sanctum
    {616, "wotlk-eoe"},    // Eye Of Eternity
    {619, "wotlk-ok"},     // Ahn'kahet: The Old Kingdom
    {624, "voa"},          // Vault of Archavon
    {631, "icc"},          // Icecrown Citadel
    {632, "wotlk-fos"},    // The Forge of Souls
    {650, "wotlk-toc"},    // Trial of the Champion
    {658, "wotlk-pos"},    // Pit of Saron
    {724, "rs"},           // Ruby Sanctum
};

// Empty: the map has none
constexpr std::string_view NameOf(uint32 map)
{
    for (Entry const& entry : ENTRIES)
        if (entry.Map == map)
            return entry.Name;
    return {};
}

// None: no instance strategy
constexpr std::optional<uint32> MapOf(std::string_view name)
{
    for (Entry const& entry : ENTRIES)
        if (entry.Name == name)
            return entry.Map;
    return std::nullopt;
}
}  // namespace InstanceStrategies

#endif
