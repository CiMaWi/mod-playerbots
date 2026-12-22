/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonVisits.h"

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "BotStores.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "ThreadCheck.h"

namespace
{
// By bot: its finished dungeons, sorted. Written on the world thread under the unique lock, read anywhere under the
// shared one
std::shared_mutex visitsMutex;
std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> visits;
bool loaded = false;  // world thread only

// True when the pair is new
bool Insert(std::uint32_t guid, std::uint32_t dungeon)
{
    std::vector<std::uint32_t>& finished = visits[guid];
    auto const at = std::lower_bound(finished.begin(), finished.end(), dungeon);
    if (at != finished.end() && *at == dungeon)
        return false;
    finished.insert(at, dungeon);
    return true;
}
}  // namespace

namespace DungeonVisits
{
void Load()
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonVisits::Load");
    if (loaded)
        return;
    std::size_t rows = 0;
    {
        std::unique_lock<std::shared_mutex> lock(visitsMutex);
        if (PreparedQueryResult result =
                PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_BOT_DUNGEON_ALL)))
        {
            do
            {
                Field* fields = result->Fetch();
                if (Insert(fields[0].Get<uint32>(), fields[1].Get<uint32>()))
                    ++rows;
            } while (result->NextRow());
        }
    }
    BotStores::RegisterForget("dungeon visits",
                              [](uint32 guid)
                              {
                                  std::unique_lock<std::shared_mutex> lock(visitsMutex);
                                  visits.erase(guid);
                              });
    loaded = true;
    std::size_t bots = 0;
    {
        std::shared_lock<std::shared_mutex> lock(visitsMutex);
        bots = visits.size();
    }
    LOG_INFO("playerbots", "Dungeon visits: loaded {} rows of {} bots", rows, bots);
}

void Note(Player* bot, std::uint32_t dungeon)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonVisits::Note");
    if (!bot || !dungeon || !loaded)
        return;
    std::uint32_t const guid = bot->GetGUID().GetCounter();
    {
        std::unique_lock<std::shared_mutex> lock(visitsMutex);
        if (!Insert(guid, dungeon))
            return;
    }
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_BOT_DUNGEON);
    stmt->SetData(0, guid);
    stmt->SetData(1, dungeon);
    PlayerbotsDatabase.Execute(stmt);
}

bool Finished(std::uint32_t guid, std::uint32_t dungeon)
{
    std::shared_lock<std::shared_mutex> lock(visitsMutex);
    auto const it = visits.find(guid);
    return it != visits.end() && std::binary_search(it->second.begin(), it->second.end(), dungeon);
}
}  // namespace DungeonVisits
