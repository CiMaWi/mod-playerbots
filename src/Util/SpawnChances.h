/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright information
 * Released under GNU GPL v2 license, you may redistribute it
 * and/or modify it under version 2 of the License, or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SPAWNCHANCES_H
#define PLAYERBOTS_SPAWNCHANCES_H

#include <algorithm>
#include <cstdint>
#include <vector>

struct CreatureData;
struct GameObjectData;

// A creature or object that a spawn may stand as, and the share of its respawns that it does
struct SpawnEntry
{
    std::uint32_t entry{0};
    float chance{1.0f};
};

// Relative weights to chances that add up to `total`, each entry once; weights that are all 0 mean equal odds (the
// core's rule for spawn_entry). No game header: tests/node-targets-selftest.cpp
inline std::vector<SpawnEntry> ChancesOf(std::vector<SpawnEntry> const& weighted, float total = 1.0f)
{
    float sum = 0.0f;
    for (SpawnEntry const& one : weighted)
        sum += one.chance;
    std::vector<SpawnEntry> found;
    for (SpawnEntry const& one : weighted)
    {
        float const chance = total * (sum > 0.0f ? one.chance / sum : 1.0f / static_cast<float>(weighted.size()));
        auto const same = std::find_if(found.begin(), found.end(),
                                       [&one](SpawnEntry const& held) { return held.entry == one.entry; });
        if (same != found.end())
            same->chance += chance;
        else
            found.push_back({one.entry, chance});
    }
    return found;
}

// The entries of one spawn, in the order Map::ChooseSpawnEntry reads them: its group's list (spawn_group_entry), else
// its own (spawn_entry), else its row's entry. A group's minimum and maximum counts are left out of the chances
std::vector<SpawnEntry> EntriesOfSpawn(CreatureData const& data);
std::vector<SpawnEntry> EntriesOfSpawn(GameObjectData const& data);

#endif
