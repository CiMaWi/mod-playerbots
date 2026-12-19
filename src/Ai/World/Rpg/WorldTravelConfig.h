/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORLDTRAVELCONFIG_H
#define _PLAYERBOT_WORLDTRAVELCONFIG_H

#include <string>

#include "Define.h"
#include "ItemWorthTypes.h"

// The numbers of honest world travel for persistent bots (Playerbots.WorldTravel.*), read once at config load
// (PlayerbotAIConfig::WorldTravel); the initial values are the conf.dist defaults. Kept apart from PlayerbotAIConfig.h
// so that later members do not rebuild every user of that header. The rules using them are in WorldTravelRules.h.
struct WorldTravelConfig
{
    // A remaining teleport is skipped while a real player is within this many yards of the bot or the destination
    uint32 SightYards = 300;
    // Seconds a destination given up after a Stuck event is not walked to again
    uint32 StuckAvoidSeconds = 600;
    // Route search (RouteRules.h): worker threads and the cost factor of an edge flagged by a Stuck event
    uint32 RouteThreads = 1;
    uint32 StuckPenalty = 5;
    // Slot and bag worth by level band (ItemWorthRules.h) until a bot has measured its own loot rate
    // Each key holds one comma-separated value per level band (5 values; another count keeps the defaults), parsed into
    // SlotBands by the table's parser (WorldTravelConfig.cpp); the texts are the defaults of DEFAULT_SLOT_BANDS
    WorldTravel::SlotBandTable SlotBands = WorldTravel::DEFAULT_SLOT_BANDS;
    std::string SlotsLootPerHour = "15,20,25,25,30";
    std::string SlotsTripMinutes = "10,10,8,8,6";
    std::string SlotsEarnCopperPerMinute = "30,100,250,500,1000";
    // A bot's own earning rate within these percents of its band's, and the half-life of its income record (economy
    // EC3; ItemWorthRules.h AddIncome, CurrentRates)
    std::string SlotsEarnFloorPercent = "50,50,50,50,50";
    std::string SlotsEarnCeilingPercent = "200,200,200,200,200";
    std::string SlotsEarnHalfLifeHours = "4,4,4,4,4";
    std::string BagsHorizonHours = "20,30,40,40,100";
    // Percent of the money reserve (repairs, training, travel, ammo, guild) kept before buying a bag
    uint32 BagThriftPercent = 100;
    // Percent of the money above the reserve that one bag may cost
    uint32 BagBudgetPercent = 50;
    // Percent by which loot must out-worth the item a full bot destroys for it outside instances
    uint32 DestroyMarginPercent = 50;
    // Minutes until a bot would pass a vendor anyway; a trip just for selling must save more than it costs over them
    uint32 ErrandNextStopMinutes = 30;
    // WT11a: the test switch for `.playerbots traits <bot> set|reroll` (labs only)
    bool TraitsAllowEdit = false;
    // WT12a: the planner's workers (read at startup; idle ones cost nothing, and 2 could not serve 5000 bots)
    uint32 PlannerThreads = 16;
    // Questing WQ6b: how long a planner goal's key stays blocked after its goal ended without progress or its start
    // was refused (a changed quest log lifts the block sooner)
    uint32 PlannerBlockMinutes = 10;
    // WT12b: how often the live crowding data for the planner is rebuilt
    uint32 CrowdingRefreshSeconds = 5;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (WorldTravelConfig.cpp)
extern ConfigFamily<WorldTravelConfig> const WorldTravelFamily;

// The one instance (WorldTravelConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.WorldTravel.
WorldTravelConfig& WorldTravelConfigStorage();

#endif
