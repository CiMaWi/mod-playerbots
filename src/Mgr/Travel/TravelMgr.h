/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRAVELMGR_H
#define PLAYERBOTS_TRAVELMGR_H

#include <algorithm>
#include <map>
#include <random>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "AiObject.h"
#include "CreatureData.h"
#include "GameObject.h"
#include "GridDefines.h"
#include "PlayerbotAIConfig.h"
#include "WorldPosition.h"

class Player;

// The places bots go to by themselves: flight masters, inns, bankers, quest givers and the levels of the zones
class TravelMgr
{
public:
    struct FlightMasterInfo
    {
        WorldPosition pos;
        uint32        zoneId;          // resolved once at cache load
        uint32        taxiNodeId;      // DBC taxi node nearest to this flight master
        uint32        templateEntry;   // creature template ID (for ObjectGuid construction)
        uint32        dbGuid;          // DB spawn GUID (for ObjectGuid construction)
        uint32        areaId;          // the spawn's area (zoneId is its zone)
        uint32        phaseMask;       // the spawn's phase mask
        bool          phased;          // out of the normal phase or under an area's phase rows (SeesFlightMaster)
    };

    static TravelMgr& instance()
    {
        static TravelMgr instance;

        return instance;
    }

    // Navigation
    void Init();

    // The nearest master on the bot's map that the bot sees (SeesFlightMaster)
    FlightMasterInfo const* GetNearestFlightMasterInfo(Player* bot) const;
    // PA69 (G196): the bot's phase at the master's spawn (its area's phase rows that fit the bot's quest state) sees
    // the spawn (FlightChoice::MasterSeen); a master in a quest phase the bot is not in is no candidate
    bool SeesFlightMaster(Player const* bot, FlightMasterInfo const& info) const;
    std::vector<std::vector<uint32>> GetOptimalFlightDestinations(Player* bot);
    const std::vector<WorldLocation> GetTeleportLocations(Player* bot);
    const std::vector<WorldLocation> GetTeleportLocations(Player* bot, uint32 level);
    const std::vector<WorldLocation> GetTravelHubs(Player* bot);
    std::vector<WorldLocation> GetCityLocations(Player* bot);
    // Returns the world locations of quest givers the bot can accept a quest from right now
    // (level/faction valid, no unmet prereq, not in progress, quest-log + item room).
    // Backed by a startup-built per-(level, team) index; empty when there is no valid giver.
    std::vector<WorldLocation> GetValidQuestGiverLocations(Player* bot);
    std::vector<uint32> GetFlightNodesInZone(uint32 zoneId, TeamId team, uint32 excludeNode = 0) const;
    // One bank spot (the first banker listed) per capital of the side, neutral cities left out (groups and guilds
    // WS12e, the assembly step city). From the startup caches, read only
    std::vector<WorldLocation> CapitalSpots(TeamId team) const;

    // Starting history: the startup caches, read only afterwards
    struct InnInfo
    {
        WorldLocation loc;  // in front of the innkeeper
        uint32 areaId;      // the bind's area
        uint32 zoneId;
    };
    std::map<uint32, FlightMasterInfo> const& GetFlightMasters(TeamId team) const;
    std::vector<InnInfo> const& GetInns(TeamId team) const;
    bool GetZoneBracket(uint32 zoneId, uint32& low, uint32& high) const;

    std::vector<WorldLocation> const& GetLocsPerLevelCache(uint8 level) { return locsPerLevelCache[level]; }

    template <class D, class W, class URBG>
    void weighted_shuffle(D first, D last, W first_weight, W last_weight, URBG&& g)
    {
        while (first != last && first_weight != last_weight)
        {
            std::discrete_distribution<int> dd(first_weight, last_weight);
            auto i = dd(g);

            if (i)
            {
                std::swap(*first, *std::next(first, i));
                std::swap(*first_weight, *std::next(first_weight, i));
            }
            ++first;
            ++first_weight;
        }
    }

    void addBadMmap(uint32 mapId, uint8 x, uint8 y) { badMmap.push_back(std::make_tuple(mapId, x, y)); }

    bool isBadMmap(uint32 mapId, uint8 x, uint8 y)
    {
        return std::find(badMmap.begin(), badMmap.end(), std::make_tuple(mapId, x, y)) != badMmap.end();
    }

    std::vector<std::tuple<uint32, uint8, uint8>> badMmap;

private:
    TravelMgr() = default;
    ~TravelMgr() = default;

    TravelMgr(TravelMgr const&) = delete;
    TravelMgr& operator=(TravelMgr const&) = delete;

    TravelMgr(TravelMgr&&) = delete;
    TravelMgr& operator=(TravelMgr&&) = delete;

    // Navigation initialization
    void PrepareZone2LevelBracket();
    void PrepareDestinationCache();
    void PrepareQuestGiverTeleportIndex();

    // Internal types
    struct LevelBracket
    {
        uint32 low;
        uint32 high;
        bool InsideBracket(uint32 val) const { return val >= low && val <= high; }
    };

    struct BankerLocation
    {
        WorldLocation loc;
        uint32 entry;
    };

    // One (quest, giver-spawn) pair a bot might accept. Static fields are pre-extracted so
    // GetValidQuestGiverLocations can early-exit on level/race/class without touching the Quest.
    struct QuestGiverTeleportCandidate
    {
        uint32 questId;
        uint32 giverEntry;       // creature entry (used for the fine faction-reaction check at call time)
        WorldLocation loc;       // precomputed: ~5y in front of the giver spawn
        uint16 questLevel;       // 0 = unknown (falls back to bot level), mirrors Player::GetQuestLevel
        uint32 allowableRaces;   // 0 = all; Quest::GetAllowableRaces bitmask
        uint32 requiredClasses;  // 0 = all; Quest::GetRequiredClasses bitmask
    };

    // Navigation caches
    std::map<uint32, FlightMasterInfo> allianceFlightMasterCache;
    std::map<uint32, FlightMasterInfo> hordeFlightMasterCache;
    std::map<uint8, std::vector<WorldLocation>> allianceHubsPerLevelCache;
    std::map<uint8, std::vector<WorldLocation>> hordeHubsPerLevelCache;
    std::vector<InnInfo> allianceInnCache;
    std::vector<InnInfo> hordeInnCache;
    std::map<uint8, std::vector<BankerLocation>> bankerLocsPerLevelCache;
    std::unordered_map<uint32, WorldLocation> bankerEntryToLocation;
    std::map<uint8, std::vector<WorldLocation>> locsPerLevelCache;
    std::unordered_map<uint32, std::vector<WorldLocation>> creatureSpawnsByTemplate;
    std::map<uint32, LevelBracket> zone2LevelBracket;
    // Quest-giver teleport index, built once at startup by PrepareQuestGiverTeleportIndex.
    // Keyed by (level -> team -> candidates) so the hot path is an O(1) bucket lookup.
    std::map<uint32, std::map<TeamId, std::vector<QuestGiverTeleportCandidate>>> questGiverTeleportIndex;
};

#define sTravelMgr TravelMgr::instance()

#endif
