/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright information
 * Released under GNU GPL v2 license, you may redistribute it
 * and/or modify it under version 2 of the License, or (at your option) any later version.
 */

#include "SpawnChances.h"

#include "CreatureData.h"
#include "GameObjectData.h"
#include "ObjectMgr.h"
#include "SpawnData.h"

namespace
{
// A group's percents, and what they leave to 100 for the entries without one (without such an entry: for all)
std::vector<SpawnEntry> WeightsOf(std::vector<SpawnGroupEntryLimit> const& limits)
{
    float percent = 0.0f;
    std::size_t open = 0;
    for (SpawnGroupEntryLimit const& limit : limits)
    {
        percent += limit.chance;
        open += limit.chance <= 0.0f;
    }
    float const rest = std::max(0.0f, 100.0f - percent) / static_cast<float>(open ? open : limits.size());
    std::vector<SpawnEntry> weights;
    for (SpawnGroupEntryLimit const& limit : limits)
        weights.push_back({limit.entry, limit.chance + (!open || limit.chance <= 0.0f ? rest : 0.0f)});
    return weights;
}

std::vector<SpawnEntry> Entries(SpawnData const& data, std::uint32_t own)
{
    float const stands = data.spawnGroupChance > 0.0f ? data.spawnGroupChance / 100.0f : 1.0f;
    SpawnGroupRollData const* const group = sObjectMgr->GetSpawnGroupRollData(data.spawnGroupId, data.type);
    if (group && !group->entries.empty())
        return ChancesOf(WeightsOf(group->entries), stands);
    SpawnEntryList const* const choices = sObjectMgr->GetSpawnEntries(data.type, data.spawnId);
    if (!choices || choices->empty())
        return {{own, stands}};
    std::vector<SpawnEntry> weights;
    for (SpawnEntryChoice const& choice : *choices)
        weights.push_back({choice.entry, choice.probability});
    return ChancesOf(weights, stands);
}
}  // namespace

std::vector<SpawnEntry> EntriesOfSpawn(CreatureData const& data) { return Entries(data, data.id); }
std::vector<SpawnEntry> EntriesOfSpawn(GameObjectData const& data) { return Entries(data, data.id); }
