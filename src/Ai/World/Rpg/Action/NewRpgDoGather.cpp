/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgDoGather.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "Awareness.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "Creature.h"
#include "EarnRules.h"
#include "GameObject.h"
#include "GatherLive.h"
#include "GatherNodeMgr.h"
#include "GatherPassBy.h"
#include "GatherRules.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "ObjectDefines.h"
#include "ObjectMgr.h"
#include "PlaceFeed.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PoolMgr.h"
#include "ProfessionConfig.h"
#include "PvpCover.h"
#include "SharedDefines.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "WalkCompare.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"

// Base-rank gather spells, the same ids OpenLootAction::DoLoot casts.
enum GatherSpells
{
    HERB_GATHERING = 2366,
    MINING = 2575,
};

// The Status words of a gather status's own ends (professions WR13b)
constexpr char const* CIRCUIT_DONE = "circuit_done";
constexpr char const* MAP_CHANGED = "map_changed";
// Why a stop resolved (its row's third alternative, the bot's distance to the node in yd): its own harvest cast went
// at the node in this status and the node went, before or after the status targeted it (Gather::OwnTakeInStatus);
// down, seen empty within the bot's sight (SeenEmpty) or when the bot stood at it, by the words of WR13d (DownStop,
// Gather::DownCause); written off: no loot access, the harvest did not happen in time
constexpr char const* STOP_HARVESTED = "harvested";
constexpr char const* STOP_NO_LOOT = "no_loot";
constexpr char const* STOP_TIMED_OUT = GatherStopWords::TIMED_OUT;
// The bot walked toward the stop Gather::WALK_STALL_MS without moving (a fight or another pause does not count): the
// stop resolves and the status ends stuck, so the planner picks again (a trip it holds can't be dropped otherwise)
constexpr char const* STOP_UNREACHED = GatherStopWords::UNREACHED;
// The close approach to a node here; the loot pipeline's height check is Gather::HeightRefuses (IsLootPossible)
constexpr float NODE_REACH = INTERACTION_DISTANCE - 2.0f;

// Why a stop at a live node timed out (WPC8, its trace row's reason), the first that holds of what the bot read at the
// write-off: its skill below the node's; no tool for the cast; the node open to another looter; the node within
// ground reach but beyond reach above or below it (Gather::HeightRefuses, planner-4 PW17), or out of NODE_REACH; an
// autorepeat spell running (it stops the loot pipeline's open); its own harvest cast went at the spawn and the node
// stands; the loot pipeline aimed elsewhere; mounted; refused by the loot pipeline for another reason; none of these,
// and no cast
namespace TimedOutWords
{
constexpr char const* SKILL_LOW = "skill_low";
constexpr char const* NO_TOOL = "no_tool";
constexpr char const* IN_USE = "in_use";
constexpr char const* HEIGHT = "height";
constexpr char const* OUT_OF_REACH = "out_of_reach";
constexpr char const* AUTOREPEAT = "autorepeat";
constexpr char const* CAST_NO_TAKE = "cast_no_take";
constexpr char const* OTHER_TARGET = "other_target";
constexpr char const* MOUNTED = "mounted";
constexpr char const* REFUSED = "refused";
constexpr char const* NO_CAST = "no_cast";
}  // namespace TimedOutWords

namespace
{
// The last gather cast at each node spawn by any bot (WR13d, the diagnosis): the bot's guid counter and when. Bots run
// on map threads, so the record is locked; one write per harvest cast, one read per stop found down. Players' takes
// are not in it
struct HarvestNote
{
    ObjectGuid::LowType bot{0};
    uint32 ms{0};
};
std::mutex harvestNotesMutex;
std::unordered_map<ObjectGuid::LowType, HarvestNote> harvestNotes;

// How a stop whose spawn holds no live node ends, from what the bot can read now (the record, the map's store and
// pool state): taken when its own cast went at the spawn since the status began (WPC13b), else down by its cause
struct StopEnd
{
    bool taken{false};
    std::string_view cause;
};
void NoteHarvester(Player* bot, ObjectGuid::LowType stop)
{
    std::lock_guard<std::mutex> lock(harvestNotesMutex);
    harvestNotes[stop] = {bot->GetGUID().GetCounter(), std::max<uint32>(getMSTime(), 1)};
}

// Whether the bot's own gather cast went at the spawn since it reached the stop (the record NoteHarvestCast keeps)
bool OwnCastSince(Player* bot, ObjectGuid::LowType spawnId, uint32 reachMs)
{
    std::lock_guard<std::mutex> lock(harvestNotesMutex);
    auto const note = harvestNotes.find(spawnId);
    return note != harvestNotes.end() && note->second.bot == bot->GetGUID().GetCounter() &&
           GetMSTimeDiffToNow(note->second.ms) <= GetMSTimeDiffToNow(reachMs);
}

std::string_view TimedOutCause(Player* bot, GameObject* go, LootObject& lootObj, bool ownCast, bool targeted)
{
    using namespace TimedOutWords;
    GatherNodeSpawn const* spawn = sGatherNodeMgr.Find(go->GetSpawnId());
    uint16 const skill = spawn ? static_cast<uint16>(spawn->skillId) : 0;
    if (skill && (!bot->HasSkill(skill) || bot->GetSkillValue(skill) < spawn->reqSkillValue))
        return SKILL_LOW;
    if (uint32 const tool = Planner::GatherToolCategory(skill); tool && !bot->HasItemTotemCategory(tool))
        return NO_TOOL;
    if (go->getLootState() != GO_READY)
        return IN_USE;
    if (Gather::HeightRefuses(bot->GetExactDist2d(go), go->GetPositionZ() - bot->GetPositionZ(), INTERACTION_DISTANCE,
                              false) &&
        !BotMotion::WaterHolds(*bot->GetMap(), bot->GetPhaseMask(), go->GetPositionX(), go->GetPositionY(),
                               go->GetPositionZ()))
        return HEIGHT;
    if (bot->GetDistance(go) > NODE_REACH)
        return OUT_OF_REACH;
    if (bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
        return AUTOREPEAT;
    if (ownCast)
        return CAST_NO_TAKE;
    if (!targeted)
        return OTHER_TARGET;
    if (bot->IsMounted())
        return MOUNTED;
    if (!lootObj.IsLootPossible(bot))
        return REFUSED;
    return NO_CAST;
}

StopEnd DownStop(Player* bot, ObjectGuid::LowType spawnId, uint32 statusStartMs)
{
    Gather::DownFacts facts;
    GatherNodeSpawn const* spawn = sGatherNodeMgr.Find(spawnId);
    uint32 const respawnMs = spawn ? spawn->respawnSecs * IN_MILLISECONDS : 0;
    {
        std::lock_guard<std::mutex> lock(harvestNotesMutex);
        auto const note = harvestNotes.find(spawnId);
        if (note != harvestNotes.end() && GetMSTimeDiffToNow(note->second.ms) < respawnMs)
        {
            facts.ownTake = note->second.bot == bot->GetGUID().GetCounter();
            facts.otherTake = !facts.ownTake;
            if (facts.ownTake && Gather::OwnTakeInStatus(GetMSTimeDiffToNow(note->second.ms),
                                                         GetMSTimeDiffToNow(statusStartMs), respawnMs))
                return {true, STOP_HARVESTED};
        }
    }
    Map* map = bot->GetMap();
    std::vector<GameObject*> objects;
    map->GetGameObjectsBySpawnId(spawnId, objects);
    for (GameObject const* object : objects)
    {
        facts.held = true;
        if (object->isSpawned() && object->GetGoState() != GO_STATE_READY)
            facts.notReady = true;
    }
    if (uint32 const pool = sPoolMgr->IsPartOfAPool<GameObject>(spawnId))
    {
        SpawnedPoolData const& spawned = map->GetPoolData();
        facts.pooled = true;
        facts.held = spawned.IsSpawnedObject<GameObject>(spawnId);
        uint32 const up = spawned.GetSpawnedObjects(pool);
        uint32 const mother = sPoolMgr->IsPartOfAPool<Pool>(pool);
        facts.poolUp = up > (facts.held ? 1u : 0u) ||
                       (mother && spawned.GetSpawnedObjects(mother) > (spawned.IsSpawnedObject<Pool>(pool) ? 1u : 0u));
    }
    return {false, Gather::DownCause(facts)};
}

// The bot sees the spawn point empty (WR13d): it lies within the bot's sight, the map's visibility range (as a player
// sees a node on the minimap), its grid is loaded and it holds no live node. Beyond its sight the bot knows nothing
// and walks closer
bool SeenEmpty(Player* bot, WorldPosition const& pos, ObjectGuid::LowType spawnId)
{
    Map* map = bot->GetMap();
    return bot->GetExactDist(pos) <= map->GetVisibilityRange() && GatherNodeMgr::IsVerifiablyDown(map, pos, spawnId);
}
}  // namespace

void NewRpgDoGatherAction::ClearLootTargetForNode(ObjectGuid::LowType spawnId)
{
    LootObject lootTarget = AI_VALUE(LootObject, "loot target");
    if (!lootTarget.guid.IsGameObject())
        return;

    // GO instance guids are map-generated and do NOT equal spawn ids -
    // resolve the object and compare its spawn id. An unresolvable target
    // (despawned) is dead weight either way: release it too.
    GameObject* go = botAI->GetGameObject(lootTarget.guid);
    if (go && go->GetSpawnId() != spawnId)
        return;

    context->GetValue<LootObject>("loot target")->Set(LootObject());
}

void NewRpgDoGatherAction::AbandonNode(NewRpgInfo::DoGather& data, bool markVisited)
{
    ClearLootTargetForNode(data.nodeSpawnId);
    if (markVisited)
        data.visited.insert(data.nodeSpawnId);
    data.nodeSpawnId = 0;
    data.lastReach = 0;
}

bool NewRpgDoGatherAction::Execute(Event /*event*/)
{
    NewRpgInfo& info = botAI->rpgInfo;
    auto* dataPtr = std::get_if<NewRpgInfo::DoGather>(&info.data);
    if (!dataPtr)
        return false;
    auto& data = *dataPtr;

    // A dead bot can't interact with nodes: standing on them just burns the
    // timeout and wrongly writes live nodes into `visited`. Leave the state
    // untouched and resume after revive.
    if (!bot->IsAlive())
        return false;

    // Strength SG8 (PLAN 3.6): an earning ends once one and a half bounds passed, also in the middle of a lap or
    // while it waits (O(1) until then)
    if (char const* earned = Planner::EarnEnded(botAI, false))
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = earned});
        return true;
    }
    // Profession coverage WPC29: a session ends at its time or once its lag closed, also mid-lap (O(1) without one)
    if (char const* ended = Planner::SessionEnded(botAI))
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = ended});
        return true;
    }

    // Full bags: no general slot free and no held stack takes the stop's main yield (economy EC56: the take would be
    // refused for room). Stop farming and let the maintenance logic (sell/destroy) catch up.
    // Strength SG8: full bags are the needs' matter and do not end an earning; it waits while the needs' trip (an
    // interlude, after which it goes on) or the bag upkeep makes room
    std::uint32_t const stop = data.nodeSpawnId       ? data.nodeSpawnId
                               : data.circuit.empty() ? 0
                                                      : data.circuit[data.next % data.circuit.size()];
    // without a stop yet (a bridge order's first tick) the next tick judges the one targeted
    bool const bagsFull =
        Gather::NoSlotFree(AI_VALUE(uint8, "bag space")) && stop && !GatherPassBy::StacksStop(bot, stop);
    bool const earns = Planner::EarnRuns(botAI);
    if (earns && Strength::AskAtFullBags(data.bagsAsked, bagsFull))
        Planner::SituationChanged(botAI);
    if (bagsFull)
    {
        if (earns)
            return false;
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "bags_full"});
        return true;
    }

    // Teleported or summoned away: the circuit's places are on the old map,
    // the status ends. Checked before anything that uses data.nodePos.
    if (data.nodeSpawnId && bot->GetMapId() != data.nodePos.GetMapId())
    {
        ClearLootTargetForNode(data.nodeSpawnId);
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = MAP_CHANGED});
        return true;
    }

    bool runPeriodicChecks = !data.lastPassiveCheck || GetMSTimeDiffToNow(data.lastPassiveCheck) > passiveCheckInterval;
    if (runPeriodicChecks)
    {
        data.lastPassiveCheck = getMSTime();
        PlaceFeed::NoteArrival(botAI);
    }

    if (runPeriodicChecks && LetGoCovered(data))
        return true;

    // A creature stop has its own steps (professions WR20c)
    if (Gather::IsCreatureStop(data.nodeSpawnId))
        return FarmStop(data, runPeriodicChecks);

    // Periodically resolve a target the bot sees empty instead of walking all
    // the way to it (taken when the bot was harvesting it): the respawn
    // memory keeps it out until it is back.
    if (runPeriodicChecks && data.nodeSpawnId && SeenEmpty(bot, data.nodePos, data.nodeSpawnId))
    {
        StopEnd const end = DownStop(bot, data.nodeSpawnId, info.startT);
        ResolveStop(data, end.taken, false, end.cause);
        return true;
    }

    if (!data.nodeSpawnId)
    {
        TargetNextStop(data);
        return true;
    }

    // 10yd keeps the bot inside lootDistance (default 15) so the loot
    // pipeline's "loot available" trigger can fire on the node.
    if (std::optional<bool> const walking = WalkToStop(data, data.nodePos, 10.0f))
        return *walking;

    if (!data.lastReach)
        data.lastReach = getMSTime();

    GameObject* go = GatherNodeMgr::FindLiveNode(bot->GetMap(), data.nodeSpawnId);

    if (!go)
    {
        // Harvested (taken when the bot's own cast went at it) or gone. NOT
        // written off: the respawn memory brings it back on a later lap.
        StopEnd const end = DownStop(bot, data.nodeSpawnId, info.startT);
        ResolveStop(data, end.taken, false, end.cause);
        return true;
    }

    // A harvest cast is already underway - do nothing that could clobber
    // it (movement cancels the cast).
    if (bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) || bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        return false;

    // Write-off cases that do go into `visited` (this bot can't harvest
    // the node, now or later this session):
    // - IsEmpty: no access to the loot at all (quest-gated chests and
    //   anything else the index filter misses). Deliberately only the
    //   content check - positional/transient failures like the loot
    //   pipeline's Z-distance check on a slope are left to the timeout,
    //   so the bot doesn't bounce off harvestable nodes.
    // - nodeStayTime timeout: the loot pipeline failed to harvest a live
    //   node in time; without the write-off the bot would re-select it
    //   forever.
    LootObject lootObj(bot, go->GetGUID());
    bool timedOut = GetMSTimeDiffToNow(data.lastReach) > nodeStayTime;
    if (lootObj.IsEmpty() || timedOut)
    {
        // The trace (WPC8): beside the stop row, what the bot read at the write-off. Value its height above the node
        // (yd), alternatives its flat distance (yd), its own cast since it reached the stop and the loot target on
        // the node (1 or 0)
        if (!lootObj.IsEmpty())
        {
            bool const ownCast = OwnCastSince(bot, data.nodeSpawnId, data.lastReach);
            bool const targeted = AI_VALUE(LootObject, "loot target").guid == go->GetGUID();
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::TimedOut),
                TimedOutCause(bot, go, lootObj, ownCast, targeted), bot->GetPositionZ() - go->GetPositionZ(),
                {{"flat", bot->GetExactDist2d(go)},
                 {"cast", ownCast ? 1.0f : 0.0f},
                 {"target", targeted ? 1.0f : 0.0f}},
                data.nodeSpawnId);
        }
        ResolveStop(data, false, true, lootObj.IsEmpty() ? STOP_NO_LOOT : STOP_TIMED_OUT);
        return true;
    }

    // Keep the loot pipeline pointed at our node, not a stale previous one:
    // otherwise its move-to-loot (higher relevance) pulls the bot toward the
    // old target while our approach pulls toward this one, and they fight.
    // Don't override a valid target the pipeline is already busy with in loot
    // range (e.g. a corpse right next to us).
    LootObject currentTarget = AI_VALUE(LootObject, "loot target");
    bool keepCurrent = !currentTarget.IsEmpty() && currentTarget.IsLootPossible(bot) &&
                       AI_VALUE2(float, "distance", "loot target") <= sPlayerbotAIConfig.LootDistance;
    if (currentTarget.guid != go->GetGUID() && !keepCurrent)
        context->GetValue<LootObject>("loot target")->Set(LootObject(bot, go->GetGUID()));

    // Drive the close approach ourselves when out of interaction range. The
    // loot pipeline's own move-to-loot can't: it is gated on IsLootPossible
    // (whose Z check fails for nodes well above/below the bot - ledges,
    // underwater kelp), and it approaches via LOS-sampled offset points,
    // which find nothing when the node sits behind an obstacle (los=false
    // around a corner). A validated path (exact_waypoint false) climbs,
    // descends and routes around geometry to the node. This only runs when
    // the pipeline's higher-relevance approach already failed to move this
    // tick; a node with no reachable path is retired by the timeout above.
    if (!lootObj.IsLootPossible(bot) || bot->GetDistance(go) > NODE_REACH)
    {
        if (bot->isMoving())
            return false;
        return MoveTo(bot->GetMapId(), data.nodePos.GetPositionX(), data.nodePos.GetPositionY(),
                      data.nodePos.GetPositionZ(), false, false, false, false);
    }

    // The loot pipeline only dismounts, it never leaves shapeshift form. Drop
    // the form only when it actually blocks the gather cast (per the spell's
    // own stance rules: Herb Gathering is explicitly allowed in flight forms,
    // while e.g. Travel Form blocks it). We're in interaction range here (the
    // approach branch above returned otherwise), so the bot keeps its form
    // speed while approaching. No-op for non-druids (FORM_NONE).
    if (bot->GetShapeshiftForm() != FORM_NONE)
    {
        uint32 gatherSpellId = lootObj.skillId == SKILL_MINING ? MINING : HERB_GATHERING;
        SpellInfo const* gatherSpell = sSpellMgr->GetSpellInfo(gatherSpellId);
        if (gatherSpell && gatherSpell->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK)
        {
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            return true;
        }
    }

    // In range with the pipeline pointed at our node: it casts the gather
    // spell (NoteHarvestCast) and loots. While it works, Add() returns false
    // and this idles.
    return AI_VALUE(LootObjectStack*, "available loot")->Add(go->GetGUID());
}

std::optional<bool> NewRpgDoGatherAction::WalkToStop(NewRpgInfo::DoGather& data, WorldPosition const& pos, float reach)
{
    if (bot->GetExactDist(pos) <= reach)
        return std::nullopt;
    bool const first = !data.walkTickMs;
    uint32 const sinceLast = first ? 0 : GetMSTimeDiffToNow(data.walkTickMs);
    data.walkTickMs = std::max<uint32>(getMSTime(), 1);
    // Awareness AS18c (AS.33): the walk found no way round a creature on its way to the stop (Steering::TakeBlocked;
    // a trip under it takes it first): the stop is left as one not reached. AS.65: the status goes on to its next stop
    // and ends with the danger outcome only at the third such stop (AwarenessRules::PassesBlocked)
    bool const blocked = !botAI->GetTravel().Trip() && Steering::TakeBlocked(botAI);
    if (blocked)
    {
        if (blockedStatusAt != botAI->rpgInfo.startT)
        {
            blockedStatusAt = botAI->rpgInfo.startT;
            blockedStops = 0;
        }
        if (AwarenessRules::PassesBlocked(true, blockedStops))
        {
            if (Gather::IsCreatureStop(data.nodeSpawnId))
                ResolveFarmStop(data, false, GatherStopWords::UNREACHED, false, true);
            else
                ResolveStop(data, false, true, STOP_UNREACHED);
            return true;
        }
        Awareness::RaiseWalkDanger(botAI);
    }
    WalkCompare::Look(data.walkTwin, botAI,
                      {WalkCompare::Site::Gather, WalkWatch::GoalAt(ObjectGuid::Empty, pos), data.nodeSpawnId, first});
    bool const stalled =
        !blocked &&
        Gather::WalkStalled(data.walkAnchor, data.walkStalledMs, first, sinceLast,
                            {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, Steering::Walks(botAI));
    if (stalled)
        WalkCompare::GaveUp(data.walkTwin, botAI, "stalled");
    if (blocked || stalled)
    {
        if (Gather::IsCreatureStop(data.nodeSpawnId))
            ResolveFarmStop(data, false, GatherStopWords::UNREACHED, false, true);
        else
            ResolveStop(data, false, true, STOP_UNREACHED);
        RpgStatus::End(botAI, blocked ? StatusEnd::Outcome::Danger : StatusEnd::Outcome::Stuck,
                       {.word = blocked ? "way_blocked" : STOP_UNREACHED});
        return true;
    }
    return Away(pos, reach).value_or(true);
}

namespace
{
// Where a circuit's stop is: a node's or a creature's spawn point
std::optional<WorldPvp::CoverPoint> StopPoint(uint32 key)
{
    if (Gather::IsCreatureStop(key))
    {
        CreatureData const* const creature = sObjectMgr->GetCreatureData(key & ~Gather::CREATURE_STOP);
        return creature ? std::optional<WorldPvp::CoverPoint>({creature->posX, creature->posY, creature->posZ})
                        : std::nullopt;
    }
    GatherNodeSpawn const* const spawn = sGatherNodeMgr.Find(key);
    return spawn ? std::optional<WorldPvp::CoverPoint>(
                       {spawn->pos.GetPositionX(), spawn->pos.GetPositionY(), spawn->pos.GetPositionZ()})
                 : std::nullopt;
}
}  // namespace

bool NewRpgDoGatherAction::WaitsForCovered(NewRpgInfo::DoGather const& data, WorldPvp::Cover const& cover, bool& leaves)
{
    if (!cover.count)
        return false;
    uint32 const now = getMSTime();
    bool open = false;
    bool covered = false;
    // On the last lap only the stops still ahead are left
    bool const lastLap = !Planner::EarnRuns(botAI) && data.lap + 1 >= data.laps;
    for (std::size_t i = lastLap ? data.next : 0; i < data.circuit.size(); ++i)
        if (uint32 const key = data.circuit[i];
            !data.visited.contains(key) && !botAI->rpgInfo.gatherMemory.Away(key, now))
            if (std::optional<WorldPvp::CoverPoint> const at = StopPoint(key))
                (WorldPvp::Covers(cover, *at) ? covered : open) = true;
    WorldPvp::CoverAct const act = WorldPvp::PickUnderCover(botAI, WorldPvp::CoverWork::Gather, open, covered, true);
    leaves = act == WorldPvp::CoverAct::Open;
    return act == WorldPvp::CoverAct::Wait;
}

bool NewRpgDoGatherAction::LetGoCovered(NewRpgInfo::DoGather& data)
{
    if (!data.nodeSpawnId || data.killedMs || bot->IsInCombat() || bot->IsNonMeleeSpellCast(false))
        return false;
    // The creature once it is found, else the live node; the spawn point of a stop not in sight yet is the walk's to
    // wait for
    WorldObject const* const target =
        Gather::IsCreatureStop(data.nodeSpawnId)
            ? static_cast<WorldObject*>(botAI->GetCreature(data.targetGuid))
            : static_cast<WorldObject*>(GatherNodeMgr::FindLiveNode(bot->GetMap(), data.nodeSpawnId));
    if (!target || !WorldPvp::LetsGoCovered(botAI, target))
        return false;
    if (data.next < data.circuit.size() && data.circuit[data.next] == data.nodeSpawnId)
        ++data.next;
    AbandonNode(data);
    data.creatureEntry = 0;
    data.targetGuid.Clear();
    return true;
}

bool NewRpgDoGatherAction::TargetNextStop(NewRpgInfo::DoGather& data)
{
    NewRpgInfo& info = botAI->rpgInfo;
    GatherNodeSpawn const* target = nullptr;
    WorldPvp::Cover const cover = WorldPvp::LookForCover(botAI);
    bool leavesCovered = false;
    if (data.circuit.empty())
    {
        // No circuit (a bridge order): the nearest live node, one after the
        // other, until none is near
        bool coveredSeen = false;
        auto const leaves = [&](GatherNodeSpawn const& node)
        {
            bool const covered =
                cover.count &&
                WorldPvp::Covers(cover, {node.pos.GetPositionX(), node.pos.GetPositionY(), node.pos.GetPositionZ()});
            coveredSeen = coveredSeen || covered;
            return covered;
        };
        target = sGatherNodeMgr.GetNearestLiveNode(bot, data.visited, nodeSwitchDistance, leaves);
        switch (WorldPvp::PickUnderCover(botAI, WorldPvp::CoverWork::Gather, target, coveredSeen, true))
        {
            case WorldPvp::CoverAct::Wait:
                return false;
            case WorldPvp::CoverAct::All:
                if (!target && coveredSeen)
                    target = sGatherNodeMgr.GetNearestLiveNode(bot, data.visited, nodeSwitchDistance,
                                                               [](GatherNodeSpawn const&) { return false; });
                break;
            case WorldPvp::CoverAct::Open:
                break;
        }
        if (!target)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished);
            return false;
        }
    }
    else
    {
        // The stops in walk order, lap after lap: one the bot took or found
        // empty waits out its respawn (its gather memory, which outlives the
        // status), a written-off one is skipped, one it sees empty from here
        // resolves at once (WR13d)
        uint32 const now = getMSTime();
        // Strength SG8 (PLAN 3.6): an earning walks lap after lap until its own end (reached or short), its purse and
        // goods read at each lap's end; a lap read with no stop back waits there for the first respawn
        bool const earning = Planner::EarnRuns(botAI);
        if (earning && data.lap && !data.next &&
            std::none_of(data.circuit.begin(), data.circuit.end(),
                         [&](uint32 key) { return !data.visited.contains(key) && !info.gatherMemory.Away(key, now); }))
            return false;
        if (WaitsForCovered(data, cover, leavesCovered))
            return false;
        bool earnAsked = false;
        bool wrapped = false;
        while (!target && (earning || data.lap < data.laps))
        {
            if (data.next >= data.circuit.size())
            {
                data.next = 0;
                if (earning && std::exchange(wrapped, true))
                    return false;  // a whole lap and nothing back (a stop seen empty from afar): it waits
                ++data.lap;
                // Strength SG8: an earning asks its end after a lap (the purse and the goods read once)
                if (!earnAsked)
                {
                    earnAsked = true;
                    if (char const* earned = Planner::EarnEnded(botAI, true))
                    {
                        RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = earned});
                        return false;
                    }
                }
                continue;
            }
            // A creature stop (WR20c): its spawn point from the world's creature data; it resolves when the bot
            // comes there (FarmStop)
            uint32 const key = data.circuit[data.next];
            if (Gather::IsCreatureStop(key))
            {
                CreatureData const* creature = sObjectMgr->GetCreatureData(key & ~Gather::CREATURE_STOP);
                if (!creature || data.visited.contains(key) || info.gatherMemory.Away(key, now))
                {
                    ++data.next;
                    continue;
                }
                if (leavesCovered && WorldPvp::Covers(cover, {creature->posX, creature->posY, creature->posZ}))
                {
                    ++data.next;
                    continue;
                }
                if (creature->mapid != bot->GetMapId())
                {
                    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = MAP_CHANGED});
                    return false;
                }
                data.nodeSpawnId = key;
                data.nodePos = WorldPosition(creature->mapid, creature->posX, creature->posY, creature->posZ);
                data.creatureEntry = creature->id;
                data.targetGuid.Clear();
                data.killedMs = 0;
                data.skinSeenMs = 0;
                data.lastReach = 0;
                data.harvestCast = false;
                data.walkAnchor = {};
                data.walkStalledMs = 0;
                data.walkTickMs = 0;
                return true;
            }
            GatherNodeSpawn const* spawn = sGatherNodeMgr.Find(key);
            if (!spawn || data.visited.contains(spawn->spawnId) || info.gatherMemory.Away(spawn->spawnId, now))
            {
                ++data.next;
                continue;
            }
            if (leavesCovered && WorldPvp::Covers(cover, {spawn->pos.GetPositionX(), spawn->pos.GetPositionY(),
                                                          spawn->pos.GetPositionZ()}))
            {
                ++data.next;
                continue;
            }
            if (spawn->pos.GetMapId() == bot->GetMapId() && SeenEmpty(bot, spawn->pos, spawn->spawnId))
            {
                data.nodeSpawnId = spawn->spawnId;
                data.nodePos = spawn->pos;
                StopEnd const end = DownStop(bot, spawn->spawnId, info.startT);
                ResolveStop(data, end.taken, false, end.cause);  // the stop is due: next moves on
                continue;
            }
            target = spawn;
        }
        if (!target)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = CIRCUIT_DONE});
            return false;
        }
        if (target->pos.GetMapId() != bot->GetMapId())
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = MAP_CHANGED});
            return false;
        }
    }
    data.nodeSpawnId = target->spawnId;
    data.nodePos = target->pos;
    data.lastReach = 0;
    data.walkAnchor = {};
    data.walkStalledMs = 0;
    data.walkTickMs = 0;
    return true;
}

void NewRpgDoGatherAction::NoteHarvestCast(PlayerbotAI* botAI, ObjectGuid node)
{
    // A skin cast on a corpse of the current creature stop's kind (WR20c): the stop's kill, skinned. The loot and skin
    // actions hold the ticks the status's own watch would see the skin on
    if (node.IsCreatureOrVehicle())
    {
        auto* data = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data);
        Creature* creature = botAI->GetCreature(node);
        // Every skin is noted by its creature stop's key, so a bot that let the hide through knows its taker (EC57)
        if (creature && creature->GetSpawnId())
            NoteHarvester(botAI->GetBot(), creature->GetSpawnId() | Gather::CREATURE_STOP);
        if (!creature || !data || !data->creatureEntry || creature->GetEntry() != data->creatureEntry)
            return;
        if (data->targetGuid.IsEmpty() && creature->isTappedBy(botAI->GetBot()))
        {
            data->targetGuid = node;
            data->killedMs = std::max<uint32>(getMSTime(), 1);
        }
        if (data->targetGuid == node)
            data->harvestCast = true;
        return;
    }
    GameObject* go = node.IsGameObject() ? botAI->GetGameObject(node) : nullptr;
    if (!go)
        return;
    // A node: the record, which the stop that resolves reads (DownStop), whether the status targets it yet or not
    if (go->GetSpawnId())
        NoteHarvester(botAI->GetBot(), go->GetSpawnId());
}

ObjectGuid::LowType NewRpgDoGatherAction::LastHarvester(ObjectGuid::LowType spawnId, uint32 withinMs, uint32& agoMs)
{
    std::lock_guard<std::mutex> lock(harvestNotesMutex);
    auto const note = harvestNotes.find(spawnId);
    if (note == harvestNotes.end())
        return 0;
    agoMs = GetMSTimeDiffToNow(note->second.ms);
    return agoMs <= withinMs ? note->second.bot : 0;
}

void NewRpgDoGatherAction::ResolveStop(NewRpgInfo::DoGather& data, bool taken, bool writeOff, std::string_view cause)
{
    using namespace Professions;
    GatherNodeSpawn const* spawn = sGatherNodeMgr.Find(data.nodeSpawnId);
    bool const planned = data.next < data.circuit.size() && data.circuit[data.next] == data.nodeSpawnId;
    // The stop's row (WR13b): taken or not, its number in walk order (0 off a circuit), the lap, the node's entry and
    // the cause with the bot's distance to the node
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Gather),
                       ReasonWord(taken ? Reason::Supply : Reason::NoSource),
                       planned ? static_cast<float>(data.next + 1) : 0.0f,
                       {{"lap", static_cast<float>(data.lap + 1)},
                        {"entry", spawn ? static_cast<float>(spawn->entry) : 0.0f},
                        {cause, bot->GetExactDist(data.nodePos)}},
                       data.nodeSpawnId);
    ++data.span.resolved;  // the observed rate's span counts the rows part 4 counts (WPC13b)
    if (taken)
        ++data.span.takes;
    // The respawn memory: taken, found empty or written off, the bot comes back after the respawn at the earliest
    if (spawn)
        botAI->rpgInfo.gatherMemory.Note(spawn->spawnId, getMSTime(), spawn->respawnSecs * IN_MILLISECONDS);
    // A pool of one live node holds none until the taken node's respawn draws the next point (PoolMgr::UpdatePool at
    // the respawn, through the mother pool when there is one): its other points on the circuit are noted for that long
    // too (professions WPC27b), so no lap walks to them. The outermost pool of one node: a mother of one node over
    // five spots, all five spots' points. Only the circuit's: the memory holds about a lap's stops
    if (uint32 const pool = taken && spawn ? Gather::OneNodePool(spawn->pools) : 0)
        if (std::vector<ObjectGuid::LowType> const* members = sGatherNodeMgr.PoolMembers(pool))
            for (ObjectGuid::LowType const member : *members)
                if (member != spawn->spawnId &&
                    std::find(data.circuit.begin(), data.circuit.end(), member) != data.circuit.end())
                    botAI->rpgInfo.gatherMemory.Note(member, getMSTime(), spawn->respawnSecs * IN_MILLISECONDS);
    if (planned)
        ++data.next;
    // Off a circuit every node is taken once; on it only a written-off one stays out
    AbandonNode(data, writeOff || data.circuit.empty());
}
