/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "UnreachedSpawns.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>

#include "BotMotion.h"
#include "Creature.h"
#include "GameObject.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlayerbotsDatabase.h"
#include "QueryResult.h"
#include "Timer.h"

namespace UnreachedSpawns
{
namespace
{
// The causes PA199d's build writes (quest-node-rows.js UNREACHED_CAUSES), by index
constexpr std::string_view WATER = "water";
constexpr std::array<std::string_view, 3> CAUSES = {"island", "no_floor", WATER};
constexpr uint8 KIND_CREATURE = 0;
constexpr uint8 KIND_OBJECT = 1;

struct Listed
{
    uint16 map{0};
    uint8 cause{0};
};

using Table = std::unordered_map<uint64, Listed>;

uint64 KeyOf(uint8 kind, uint32 spawnId) { return (static_cast<uint64>(kind) << 32) | spawnId; }

// Owned here for the server's life; the atomic pointer is the publication (release at the load, acquire at a read)
std::unique_ptr<Table const> owned;
std::atomic<Table const*> published{nullptr};
}  // namespace

void Load()
{
    if (published.load(std::memory_order_acquire))
        return;
    uint32 const started = getMSTime();
    auto table = std::make_unique<Table>();
    uint32 skipped = 0;
    std::array<uint32, CAUSES.size()> byCause{};
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT kind, guid, map, cause FROM playerbots_unreached_spawn"))
    {
        table->reserve(result->GetRowCount());
        do
        {
            Field* fields = result->Fetch();
            uint8 const kind = fields[0].Get<uint8>();
            std::string const cause = fields[3].Get<std::string>();
            auto const word = std::find(CAUSES.begin(), CAUSES.end(), cause);
            if ((kind != KIND_CREATURE && kind != KIND_OBJECT) || word == CAUSES.end())
            {
                ++skipped;
                continue;
            }
            uint8 const index = static_cast<uint8>(word - CAUSES.begin());
            ++byCause[index];
            table->emplace(KeyOf(kind, fields[1].Get<uint32>()), Listed{fields[2].Get<uint16>(), index});
        } while (result->NextRow());
    }
    LOG_INFO("server.loading",
             ">> Loaded {} unreached spawns ({} island, {} no_floor, {} water; {} rows of an unknown kind or cause "
             "skipped) in {} ms; an approach refuses a listed spawn at its spawn point",
             table->size(), byCause[0], byCause[1], byCause[2], skipped, GetMSTimeDiffToNow(started));
    owned = std::move(table);
    published.store(owned.get(), std::memory_order_release);
}

uint32 SpawnOf(WorldObject const* object)
{
    if (!object)
        return 0;
    if (Creature const* creature = object->ToCreature())
        return creature->GetSpawnId();
    if (GameObject const* go = object->ToGameObject())
        return go->GetSpawnId();
    return 0;
}

std::string_view CauseOf(WorldObject const* object)
{
    Table const* const table = published.load(std::memory_order_acquire);
    if (!table || table->empty() || !object)
        return {};
    uint32 const spawn = SpawnOf(object);
    if (!spawn)
        return {};
    auto const it = table->find(KeyOf(object->ToCreature() ? KIND_CREATURE : KIND_OBJECT, spawn));
    if (it == table->end() || it->second.map != object->GetMapId())
        return {};
    std::string_view const cause = CAUSES[it->second.cause];
    // Water-movement WM8b: a bot dives to it
    if (cause == WATER && BotMotion::WaterHolds(*object->GetMap(), object->GetPhaseMask(), object->GetPositionX(),
                                                object->GetPositionY(), object->GetPositionZ()))
        return {};
    return cause;
}

std::string_view CauseOfSpawn(uint8 kind, uint32 spawnId)
{
    Table const* const table = published.load(std::memory_order_acquire);
    if (!table)
        return {};
    auto const it = table->find(KeyOf(kind, spawnId));
    return it == table->end() ? std::string_view{} : CAUSES[it->second.cause];
}

float YardsFromSpawn(WorldObject const* object)
{
    Creature const* const creature = object ? object->ToCreature() : nullptr;
    if (!creature)
        return 0.0f;
    CreatureData const* const data = sObjectMgr->GetCreatureData(creature->GetSpawnId());
    if (!data)
        return std::numeric_limits<float>::max();
    return creature->GetExactDist(data->posX, data->posY, data->posZ);
}

std::size_t Count()
{
    Table const* const table = published.load(std::memory_order_acquire);
    return table ? table->size() : 0;
}
}  // namespace UnreachedSpawns
