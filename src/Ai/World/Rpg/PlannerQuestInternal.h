/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERQUESTINTERNAL_H
#define _PLAYERBOT_PLANNERQUESTINTERNAL_H

// What the quest index's server side (PlannerQuests.cpp) shares with its GM commands and harnesses
// (PlannerQuestCommands.cpp), the spawn gather's (PlannerFields.cpp) and the quest statistics (PlannerQuestStats.cpp):
// the goals job's published data, the node targets' spawns and build, and a few statistics and census helpers.
// Included by those .cpp files only, never by a header

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Define.h"
#include "NodeTargets.h"
#include "ObjectGuid.h"
#include "QuestIndex.h"
#include "QuestPlanTypes.h"
#include "SpawnChances.h"

class ChatHandler;
struct CreatureData;
struct GameObjectData;

namespace Planner
{
class NodeZones;
class UpkeepIndex;
struct QuestUseGather;

// PlannerQuestUses.cpp, for the gather (world thread). A creature spawned lying dead (stand state or dynamic flag)
bool LooksDead(uint32 entry);
// The entries a spell's own effects give kill credit for
std::vector<uint32> SpellCredits(uint32 spellId);
// The spells a spell's effects cast, and those theirs, ascending (UseSpell::triggers)
std::vector<uint32> TriggersOf(uint32 spellId);
// Adds to the uses what credits a kill target when a quest item's spell hits it, and the hand rows
void GatherUseCredits(QuestUseGather& uses, std::unordered_set<uint32> const& kills);
// Adds the quests' usable items, their spells and what those spells credit or summon (QuestGather::uses)
void GatherUses(QuestGather& input);

// PlannerQuestScenes.cpp, for the gather (world thread). What a giver's SmartAI does when its quest is accepted: starts
// a path or a follow; turns on the player and credits the event when beaten; may start a scene (`spawns`: the giver's
// spawns); brings the creature out; gives the event with nothing left to do
bool StartsEscort(uint32 creature, uint32 questId);
bool BeatenForEvent(uint32 creature, uint32 questId);
bool StartsScene(uint32 creature, uint32 questId, std::vector<uint32> const* spawns);
bool SummonsAtAccept(uint32 giver, uint32 questId, uint32 creature);
bool GivenByAccept(uint32 creature, uint32 questId);
// The credits creatures give through their gossip, each with its talk (TalkCredit::creature: who gives it)
struct TalkCredits
{
    std::unordered_map<uint64, TalkCredit> own;  // creature << 32 | the entry it credits
    std::unordered_map<uint32, TalkCredit>
        kills;  // credited entry -> the creature that gives it (a spawned one, the lowest)
    std::unordered_map<uint32, TalkCredit> events;              // quest -> the creature that gives its event
    std::unordered_map<uint32, std::vector<TalkCredit>> items;  // item -> the creatures that hand it out
    std::unordered_map<uint32, std::vector<uint32>> spawned;    // every creature the world spawns -> its spawns
};
TalkCredits GatherTalkCredits();
// A kill objective's credit by talk: its own creature's gossip, else another's
TalkCredit TalkOf(TalkCredits const& credits, uint32 target);
// The talk that hands out a quest's item
TalkCredit ItemTalkOf(TalkCredits const& credits, uint32 questId, uint32 item);

// Awareness's ground at a place for a healthy bot of the level and side (Awareness::GroundAt, lock-free, any thread):
// the planner's DeadlyAt (questing-2 QS16b)
bool DeadlyByAwareness(Place const& place, std::uint8_t level, std::uint8_t side);

// The published data a goals job reads, taken on the calling thread with the core's grey level difference
struct QuestJobData
{
    std::shared_ptr<PlannerIndexes const> indexes;
    std::shared_ptr<QuestIndex const> quests;
    std::shared_ptr<QuestStatsView const> stats;
    std::shared_ptr<CrowdingSnapshot const> crowding;
    // Questing-2 QS24c: the route's node targets, held by the job (null until published, or refused)
    std::shared_ptr<NodeTargets const> nodes;
    // Questing-3 QT3b: each travel node's zone (NodeZones), published with the node targets and the quest index
    std::shared_ptr<NodeZones const> zones;

    // The pointers stay valid while this data (or a copy of its shared pointers) lives; travel: the way's price
    // (a goals job's JobTravel), empty = straight yards
    RouteContext Context(TravelCost travel = {}) const
    {
        RouteContext context;
        context.travel = std::move(travel);
        context.deadly = DeadlyByAwareness;
        context.quests = quests.get();
        context.indexes = indexes.get();
        context.stats = stats.get();
        context.crowding = crowding.get();
        return context;
    }
};

// Taken on the calling thread: the published indexes, quests, statistics and crowding, each null while not built
QuestJobData QuestJobDataNow();

// The class-quest table's spells the bot's class trainer teaches (upkeep WU20a): their quests are ordinary ones
std::vector<uint32> ClassTrainerTaught(UpkeepIndex const& upkeep, uint8 cls);

inline uint32 MsSince(std::chrono::steady_clock::time_point start)
{
    return static_cast<uint32>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

// PlannerQuestStats.cpp. World thread, at startup before any bot logs in (StartQuestIndex): the stored totals, one
// query; events before the load are not counted
void LoadQuestStats();
// Whether the quest statistics are loaded; events before the load are not counted
bool QuestStatsLoaded();
// `planner quest stats`: the statistics' counts, load and flushes
bool HandleQuestStats(ChatHandler* handler);
// The quest's statistics per level band, under `planner quest <id>`
void SendQuestStats(ChatHandler* handler, uint32 questId);
// PlannerQuestBrings.cpp: adds the acts that bring a hidden source of a quest item out (QuestGather::brings). World
// thread, in GatherQuests after the sources and the uses; friendlyTo: the sides that cannot attack a creature template
// World thread, after the gather's relations: the givers and enders that no spawn holds and something calls. An item's
// call goes into input.calls; the object whose click or talk calls one becomes the quest's giver or ender itself, so
// the planner knows the place, and the bot calls the person there (NewRpgQuestCall.cpp). So too the enders that lie
// without their quest flag until an item revives them, and the repeatable quests that pay such an item (partnerOf)
void GatherCalls(QuestGather& input);
void GatherBrings(QuestGather& input, std::function<std::uint8_t(uint32)> const& friendlyTo);
// PlannerQuestActs.cpp: adds the acts that a script credits (QuestGather::acts). World thread, in GatherQuests
void GatherActs(QuestGather& input);
// PlannerQuestItems.cpp: what each container item always holds (item_loot_template at a full chance), items ascending
std::unordered_map<uint32, std::vector<uint32>> PackedItems();
// PlannerQuestItems.cpp: adds the vendors of the quests' items and how such items are made in the bags
// (QuestGather::sells, makes). World thread, in GatherQuests after the uses; hostileTo: the sides a creature template
// does not serve
void GatherQuestItems(QuestGather& input, std::function<std::uint8_t(uint32)> const& hostileTo);
// WT36a: the capability census's log line at the index build (`planner capability` prints it in full)
void LogCapabilityCensus(QuestIndex const& quests);

// WQ13, PlannerFields.cpp: a continent's creature or object spawn for the node targets (world thread, in the gather);
// none off the continents or without a template. `one`: which of the spawn's creatures
std::optional<FieldSpawn> FieldCreature(ObjectGuid::LowType guid, CreatureData const& data, SpawnEntry const& one);
std::optional<FieldSpawn> FieldObject(ObjectGuid::LowType guid, GameObjectData const& data, SpawnEntry const& one);
// Posts the node targets' build of the gathered spawns (BuildNodeTargets) to the planner pool
void PostNodeTargetsBuild(std::shared_ptr<std::vector<FieldSpawn>> spawns);
// QS23, PlannerNodes.cpp: on a planner worker: the loaded node target rows joined to the gathered spawns; published
// once the travel graph is ready too. Nothing without loaded rows; never throws
void BuildNodeTargets(std::vector<FieldSpawn>& spawns);
// Questing-3 QT3b, PlannerNodes.cpp: the nodes' zones, built and published once from the graph, the node targets and
// the quest index by whichever of the two publishes comes last (each calls it after its own); null until then
void PublishNodeZones();
std::shared_ptr<NodeZones const> Zones();
// QS24d, PlannerNodes.cpp: the node targets' two tables as they stand, read synchronously on the world thread (the
// startup load and the lab's `planner benchfixture`); byKind counts the rows per kind, the last an unknown kind
struct NodeTargetTables
{
    std::vector<NodeTargetBuildRow> builds;
    std::vector<NodeTargetRow> rows;
    std::array<uint32, NODE_TARGET_KINDS + 1> byKind{};
};
NodeTargetTables QueryNodeTargetTables();
// GP8, PlannerFields.cpp: no quest leads into a place the tier keeps closed. Takes those places out of the gathered
// quests and field spawns (zones resolved on the world thread, in the gather) and logs what it left out
void LeaveOutClosedPlaces(QuestGather& input, std::vector<FieldSpawn>& fields);
}  // namespace Planner

#endif
