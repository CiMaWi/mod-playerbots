/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERINDEXVIEWS_H
#define _PLAYERBOT_PLANNERINDEXVIEWS_H

#include <cstdint>
#include <memory>
#include <unordered_set>
#include <vector>

class Player;
class Quest;

// Read access to the planner's published indexes and views
namespace Planner
{
class NodeTargets;
class PlannerIndexes;
class QuestIndex;
class UpkeepIndex;
struct CrowdingSnapshot;
struct WhoSnapshot;

// Any thread: the published indexes (null before the first build); a reader keeps its copy alive
std::shared_ptr<PlannerIndexes const> Indexes();
// False until the build finished: planners keep today's pick meanwhile
bool IndexesReady();
// True once the build failed: it is not tried again, so nothing may wait for it
bool IndexesFailed();
// Any thread: the last crowding snapshot (null before the first refresh)
std::shared_ptr<CrowdingSnapshot const> Crowding();
// Any thread (groups and guilds WS11b): the online random bots per zone of the last crowding pass (null before the
// first refresh, as Crowding()); a reader keeps its copy alive
std::shared_ptr<WhoSnapshot const> Who();
// NQ21: whether the bot may use a vendor, trainer, banker, auctioneer or inn of the faction in the (parent) zone: the
// core's interact test (Player::GetNPCIfCanInteractWith), a reaction above Unfriendly, and FarTaste::HomeService
bool Usable(Player const* bot, std::uint32_t factionTemplate, std::uint32_t zoneId);
// The faction's half of Usable
bool TradesWith(Player const* bot, std::uint32_t factionTemplate);
// World thread: how the faction template stands to the two teams (hostile: unfriendly or worse); false without one
bool ReactionsOf(std::uint32_t factionTemplate, bool& hostileToAlliance, bool& hostileToHorde);
// World thread (questing-3 QT45b): the sides a quest giver or ender of the faction template does not serve
// (QuestPlace::hostileTo; PlannerIndexes.h HostileSidesOf for a faction with reputation)
std::uint8_t GiverHostility(std::uint32_t factionTemplate);
// World thread: the spawns that exist only while their game event runs (as TravelMgr::PrepareDestinationCache)
std::unordered_set<std::uint32_t> EventCreatureSpawns();
std::unordered_set<std::uint32_t> EventObjectSpawns();
// World thread, for the quest index: the same without the spawns of the holidays that run this session
std::unordered_set<std::uint32_t> AbsentEventCreatureSpawns();
std::unordered_set<std::uint32_t> AbsentEventObjectSpawns();
// World thread: the point's zone and area on its loaded map; false when the map is not loaded or the area unknown
bool ResolveArea(std::uint32_t mapId, float x, float y, float z, std::uint32_t& zoneId, std::uint32_t& areaId);

// Startup, world thread (profession coverage WPC7a): the spells a quest's reward spell teaches, and whether the taking
// gives the item it asks for: its start item (at least one, Player::GiveQuestSourceItem) or a reward of a quest that
// must be rewarded first
std::vector<std::uint32_t> TaughtByReward(Quest const& quest);
bool GivenWithQuest(Quest const& quest, std::uint32_t item, std::uint32_t count);

// Any thread: the published quest index (null before the build); a reader keeps its copy alive
std::shared_ptr<QuestIndex const> Quests();
// False until the build finished
bool QuestsReady();
// Any thread: the published node targets (QS23; null until both the build and the graph are done, or when refused)
std::shared_ptr<NodeTargets const> Nodes();
// Any thread: whether the node targets may still publish (not loaded, loaded, or built and waiting for a graph whose
// load has not failed). Goals jobs wait while they are, as for the indexes (questing-2 QS24c); no dataset, refused,
// failed or ready is final, and the jobs then run with or without them
bool NodeTargetsPending();

// Any thread: the published upkeep index (null before the build); a reader keeps its copy alive
std::shared_ptr<UpkeepIndex const> CurrentUpkeepIndex();
// False until the build finished
bool UpkeepIndexReady();
}  // namespace Planner

#endif
