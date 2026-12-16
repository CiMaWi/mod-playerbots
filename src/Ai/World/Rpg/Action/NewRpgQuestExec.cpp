/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <ctime>
#include <list>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "AttackersValue.h"
#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotTravel.h"
#include "BroadcastHelper.h"
#include "ChatHelper.h"
#include "ClassQuestRules.h"
#include "Creature.h"
#include "G3D/Vector2.h"
#include "GameObject.h"
#include "GameTime.h"
#include "GoToRules.h"
#include "GoalInterface.h"
#include "GossipDef.h"
#include "GridTerrainData.h"
#include "Group.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "NewRpgAction.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgQuestCamp.h"
#include "NewRpgSoughtTarget.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PursuitRules.h"
#include "QuestAway.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "QuestGiveUp.h"
#include "QuestGroupBoard.h"
#include "QuestLogRules.h"
#include "QuestPackets.h"
#include "QuestPlaceRules.h"
#include "Random.h"
#include "RpgMemos.h"
#include "RpgNavMeshSnap.h"
#include "StatsWeightCalculator.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "UnreachedSpawns.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldLogStatus.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using NewRpgInternal::CampTrigger;
using NewRpgInternal::QUEST_SCAN_YARDS;

namespace
{
// WT35a: the executor's seek and engagement (adapted from mod-playerbots PR #2632, head d4e5d110; tuning values)
constexpr float QUEST_ENGAGE_YARDS = 30.0f;                   // within this and in sight: the attack
constexpr float QUEST_TARGET_MOVED_YARDS = 10.0f;             // a held target that moved this far is walked to anew
constexpr float QUEST_ARRIVE_YARDS = 10.0f;                   // at the place
constexpr uint32 QUEST_PLACE_LOOK_MS = 60 * IN_MILLISECONDS;  // at a place this long without a target: it is tried
constexpr uint32 QUEST_PLACE_STAY_MS = 5 * MINUTE * IN_MILLISECONDS;  // at a place this long: the next area
// The pursuit and walk clocks are QuestExecRules.h's. Trace rows written once per hold or walk (DoQuest::traced)
// The time a bot takes to choose its next target (questing WQ55)
constexpr uint32 TARGET_THINK_MIN_MS = 400;
constexpr uint32 TARGET_THINK_MAX_MS = 1000;
constexpr uint8 TRACED_ATTACK = 1;
constexpr uint8 TRACED_WALK = 2;
// Planner-3 PV4: a walk to a target that has gained nothing this long writes its `going` row, once
constexpr uint8 TRACED_GOING = 4;
constexpr uint32 GOING_TRACE_MS = 10 * IN_MILLISECONDS;
// How many of the nearest candidates the pick orders by sight and height before it offers PICK_CANDIDATES
constexpr std::size_t ORDERED_CANDIDATES = AwarenessRules::PICTURE_SIZE;
// Questing-2 QS28: the attack calls per hold that write a row (the night check counts calls per kill)
constexpr uint8 ATTACK_ROWS = 10;
// Groups-guilds WS17f: a member busy at its group's spot renews its mark this often (QuestFieldExec::SPOT_BUSY_MS)
constexpr uint32 SPOT_RENEW_MS = 5000;
using Planner::QuestFieldExec::SpotWord;

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    // A transition of the executor: its next step in the same check when this one took no time (questing WQ55)
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}

// Awareness ASL1: the relook's rows (`relook note`, `relook dropped`) name where the bot stands to the open flight
// stretch: its yards from the take's place and its seconds since the stretch opened; -1 with none open. O(1)
WorldLogFormat::Alternatives StretchAlternatives(PlayerbotAI* botAI, bool flight)
{
    Awareness::Store const* const store = botAI->awareness.get();
    Player* const bot = botAI->GetBot();
    bool const open = store && store->stretch.open && store->stretch.mapId == bot->GetMapId();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const yards = open ? AwarenessRules::PlanarDistance(store->stretch.x, store->stretch.y, x, y) : -1.0f;
    float const seconds = open ? GetMSTimeDiffToNow(store->stretch.startMs) / 1000.0f : -1.0f;
    return {{"flight", flight ? 1.0f : 0.0f}, {"take_yd", yards}, {"since_s", seconds}};
}

// Whether the objective in this quest-log slot (0..3 creature or object, QUEST_OBJECTIVES_COUNT + i item i) still
// needs progress; POI_NONE: whether the quest's exploration or event has not happened yet
bool SlotOpen(Quest const* quest, QuestStatusData const& progress, int32 slot)
{
    if (slot == Planner::POI_NONE)
        return quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT) && !progress.Explored;
    if (slot >= 0 && slot < QUEST_OBJECTIVES_COUNT)
        return quest->RequiredNpcOrGo[slot] != 0 &&
               progress.CreatureOrGOCount[slot] < quest->RequiredNpcOrGoCount[slot];
    int32 const item = slot - QUEST_OBJECTIVES_COUNT;
    return item >= 0 && item < QUEST_ITEM_OBJECTIVES_COUNT && quest->RequiredItemId[item] != 0 &&
           progress.ItemCount[item] < quest->RequiredItemCount[item];
}

// The step function over the bot's log and the index's places (QuestExecRules.h); false while the index is still
// building. For a step that works an objective, `place` is where
bool NextQuestStep(PlayerbotAI* botAI, Player* bot, NewRpgInfo::DoQuest const& data, Planner::QuestExec::Step& step,
                   QuestDestination& place)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;
    uint32 const questId = data.questId;
    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    Planner::QuestRecord const* record = quest ? index->Find(questId) : nullptr;
    if (!record)
    {
        step = {Planner::QuestExec::Act::NoPlace};
        return true;
    }
    QuestStatus const status = bot->GetQuestStatus(questId);
    auto const it = bot->getQuestStatusMap().find(questId);
    QuestStatusData const* progress = it != bot->getQuestStatusMap().end() ? &it->second : nullptr;
    Planner::QuestExec::LogState const log{
        progress && (status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE),
        status == QUEST_STATUS_COMPLETE};
    auto const open = [quest, progress](int32 slot) { return progress && SlotOpen(quest, *progress, slot); };
    Player* const player = bot;
    auto const hasSkill = [player](uint16 skill) { return player->HasSkill(skill); };
    Planner::QuestPlaces::Skip skip;
    if (data.left != WorldPosition())
        skip = {true, data.left.GetPositionX(), data.left.GetPositionY()};
    // Every bot goes to the nearest place (questing-3 QT.33: the circuit's pick by its plan's tasks went with it)
    auto const prefer = [](std::vector<Planner::QuestExec::Candidate> const&) { return -1; };
    uint32 const mapId = bot->GetMapId();
    step = Planner::QuestExec::Next(*record, log, open, mapId, bot->GetPositionX(), bot->GetPositionY(),
                                    static_cast<uint8>(bot->GetTeamId()), hasSkill, data.tried, skip, prefer);
    if (step.act == Planner::QuestExec::Act::Work)
        place = {WorldPosition(mapId, step.place->x, step.place->y, step.place->z),
                 Planner::QuestExec::ObjectiveAt(*record, step.objective).poiIndex,
                 Planner::QuestPlaces::Roam(*step.place)};
    step.place = nullptr;  // it points into this index snapshot
    return true;
}

// WT35g: the chain after the step's use (QuestExecRules.h): the creatures its kill step holds (KillsAfterUse) and
// the creature its talk step talks to (TalksAfterUse, 0: none)
struct UseChain
{
    std::vector<uint32> foes;
    uint32 talker{0};
};

UseChain ChainOf(NewRpgInfo::DoQuest const& data)
{
    UseChain chain;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    if (!record || objective >= Planner::QuestExec::ObjectiveCount(*record))
        return chain;
    Planner::QuestObjective const& work = Planner::QuestExec::ObjectiveAt(*record, objective);
    if (Planner::QuestExec::KillsAfterUse(work))
        chain.foes = Planner::QuestExec::KillEntries(work);
    if (Planner::QuestExec::TalksAfterUse(work))
        chain.talker = work.talk.creature;
    return chain;
}

// WT35h: a stalled walk to the turn-in's ender tries it only while another usable ender is left (QuestExecRules.h
// StallTries); without the index the ender is tried, as before
bool EnderStallTries(Player* bot, NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    return !record || Planner::QuestExec::StallTries(*record, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                                     static_cast<uint8>(bot->GetTeamId()), data.tried, data.place);
}

// questing WQ19a: whether the need an order picked last is still open in the log (its quest incomplete, its objective's
// count not met); groups-guilds WS13b: a help need's pick while the order still counts it open (no log holds it)
bool PickOpen(Player* bot, NewRpgInfo::DoQuest const& data)
{
    if (data.order &&
        Planner::QuestFieldExec::HelpOpen(data.order->open, data.questId, Planner::QuestExec::ObjectiveOf(data.place)))
        return true;
    auto const it = bot->getQuestStatusMap().find(data.questId);
    return data.quest && it != bot->getQuestStatusMap().end() &&
           bot->GetQuestStatus(data.questId) == QUEST_STATUS_INCOMPLETE &&
           SlotOpen(data.quest, it->second, data.objectiveIdx);
}
}  // namespace

bool NewRpgDoQuestAction::DoIncompleteQuest(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::Act;
    using Planner::QuestExec::Work;
    uint32 const questId = data.questId;
    if (data.pos != WorldPosition())
    {
        // The step stands while its objective is open: the log is the state (a tried place was left when tried)
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        auto const it = bot->getQuestStatusMap().find(questId);
        if (!quest || it == bot->getQuestStatusMap().end() || !SlotOpen(quest, it->second, data.objectiveIdx))
        {
            // WQ6d trace: a talk hold whose option was picked ends here when the log closed the objective
            if (data.selected)
            {
                bool const inLog = it != bot->getQuestStatusMap().end();
                Trace(bot, "talk_end", "closed", GetMSTimeDiffToNow(data.actedAt) / 1000.0f, questId,
                      {{"explored", inLog ? (it->second.Explored ? 1.0f : 0.0f) : -1.0f},
                       {"status", static_cast<float>(bot->GetQuestStatus(questId))}});
            }
            LeavePlace(data);
        }
    }
    if (data.pos == WorldPosition())
    {
        Planner::QuestExec::Step step;
        QuestDestination place{WorldPosition(), 0, 0.0f};
        if (!NextQuestStep(botAI, bot, data, step, place))
            return false;
        // Refused (the start already asked: PLAN 3.2), no open objective with a place on this map (PLAN 3.1 rule 6),
        // or every place tried without a target (locked when the run passed over a container it could not open)
        if (char const* const word = Planner::QuestExec::EndWord(step, data.lockedSeen))
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = word});
            return true;
        }
        if (step.act != Act::Work)
            return false;  // the turn-in or done: Execute follows the log's status
        data.lastReachPOI = 0;
        data.pos = place.pos;
        data.objectiveIdx = place.objectiveIdx;
        data.roam = place.roam;
        data.left = WorldPosition();
        data.place = Planner::QuestExec::KeyOf(step);
        data.work = static_cast<uint8>(step.work);
    }

    // An area trigger is walked into, no target sought (WT35f)
    if (data.work == static_cast<uint8>(Work::Explore))
        return EngageTrigger(data, data.pos);

    // Kill and loot: the bot seeks the objective's creature (a loot objective's: its item's sources) within sight,
    // on the way and at the place, and holds the nearest; object and chest the same for gameobjects (WT35e), talk
    // for the creature it talks to (WT35f)
    bool const objects = data.work == static_cast<uint8>(Work::Object) || data.work == static_cast<uint8>(Work::Chest);
    bool const talk = data.work == static_cast<uint8>(Work::Talk);
    // WT35b: a quest item at a use rule's target, or a class spell cast on it
    bool const uses = data.work == static_cast<uint8>(Work::Use) || data.work == static_cast<uint8>(Work::Cast);
    // Questing-4 QU25: an event's giver beaten down for it
    bool const beat = data.work == static_cast<uint8>(Work::Beat);
    bool const seeks = objects || talk || uses || beat || data.work == static_cast<uint8>(Work::Kill) ||
                       data.work == static_cast<uint8>(Work::Loot);
    if (seeks)
    {
        if (!data.targetGuid.IsEmpty())
            return EngageHeld(data);
        if (Planner::QuestFieldExec::LookDue(data.lastScan, GetMSTimeDiffToNow(data.lastScan)))
        {
            data.lastScan = getMSTime();
            if (SeekHeld(data))
                return true;
        }
    }

    if (!data.lastReachPOI)
    {
        float const yards = bot->GetDistance(data.pos);
        if (yards > QUEST_ARRIVE_YARDS)
            return WalkOn(data, data.pos, yards, false, data.place, QUEST_ARRIVE_YARDS);
        // Now we are near the quest objective
        ResetWalk(data);
        data.lastReachPOI = getMSTime();
        Trace(bot, "place_reached", "place", yards, questId, {{"place", static_cast<float>(data.place)}});
        return true;
    }
    // Five minutes at this place: pick again and leave it for the objective's next area, where the targets are not
    // thinned out (WT33b; the nearest-place rule would return here every time). A stretch without progress is the
    // order's give-up clock's (WT35c, Execute)
    if (GetMSTimeDiffToNow(data.lastReachPOI) >= QUEST_PLACE_STAY_MS)
    {
        WorldPosition const left = data.pos;
        LeavePlace(data);
        data.left = left;
        return true;
    }

    // A place without a target for a look round: tried, so the step function takes the objective's next place
    if (seeks && GetMSTimeDiffToNow(data.lastReachPOI) >= QUEST_PLACE_LOOK_MS &&
        (!data.lastEngage || GetMSTimeDiffToNow(data.lastEngage) >= QUEST_PLACE_LOOK_MS))
    {
        LOG_DEBUG("playerbots", "[New RPG] {} quest {}: no target at place {}, next place", bot->GetName(), questId,
                  data.place);
        Trace(bot, "place_tried", "look", bot->GetDistance(data.pos), questId,
              {{"place", static_cast<float>(data.place)}, {"tried", static_cast<float>(data.tried.size() + 1)}});
        data.tried.push_back(data.place);
        LeavePlace(data);
        return true;
    }

    // At the place without a target: the bot stands and waits (the user, 2026-11-28: the random roam looked broken;
    // a natural one comes later)
    return false;
}

bool NewRpgDoQuestAction::EngageHeld(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::Work;
    // Planner-3 PV5 (QuestFieldExec::KeepsApproach): a trip first taken for another target is dropped before this
    // target's approach
    ApproachView const approach = ApproachState();
    if (!Planner::QuestFieldExec::KeepsApproach(approach.byTrip, approach.object == data.targetGuid))
        DropApproach();
    bool const objects = data.work == static_cast<uint8>(Work::Object) || data.work == static_cast<uint8>(Work::Chest);
    bool const talk = data.work == static_cast<uint8>(Work::Talk);
    bool const uses = data.work == static_cast<uint8>(Work::Use) || data.work == static_cast<uint8>(Work::Cast);
    // WT35g: use, then kill what the use brought forth, then talk to what the kill brought forth: a held creature
    // of the chain is its step's (the current entry: a transformed target keeps its guid)
    UseChain const chain = uses ? ChainOf(data) : UseChain{};
    if ((chain.talker || !chain.foes.empty()) && data.targetGuid.IsCreatureOrVehicle())
    {
        Unit const* held = botAI->GetUnit(data.targetGuid);
        uint32 const entry = held ? held->GetEntry() : data.targetGuid.GetEntry();
        if (chain.talker && entry == chain.talker)
            return EngageTalk(data);
        if (std::find(chain.foes.begin(), chain.foes.end(), entry) != chain.foes.end())
            return EngageTarget(data);
    }
    if (data.work == static_cast<uint8>(Work::Beat))
        return EngageBeat(data);  // questing-4 QU25
    return objects ? EngageObject(data) : (talk ? EngageTalk(data) : (uses ? EngageUse(data) : EngageTarget(data)));
}

bool NewRpgDoQuestAction::SeekHeld(NewRpgInfo::DoQuest& data, uint32 only)
{
    using Planner::QuestExec::Work;
    bool const objects = data.work == static_cast<uint8>(Work::Object) || data.work == static_cast<uint8>(Work::Chest);
    bool const talk = data.work == static_cast<uint8>(Work::Talk);
    bool const uses = data.work == static_cast<uint8>(Work::Use) || data.work == static_cast<uint8>(Work::Cast);
    if (objects)
        return SeekObject(data, QUEST_SCAN_YARDS, only);
    if (talk)
        return SeekTalk(data, QUEST_SCAN_YARDS);
    if (data.work == static_cast<uint8>(Work::Beat))
        return SeekBeat(data, QUEST_SCAN_YARDS);  // questing-4 QU25
    if (uses)
    {
        UseChain const chain = ChainOf(data);
        return (chain.talker && SeekTalk(data, QUEST_SCAN_YARDS)) ||
               (!chain.foes.empty() && SeekTarget(data, QUEST_SCAN_YARDS, only)) ||
               SeekUse(data, QUEST_SCAN_YARDS, only);
    }
    if (data.work == static_cast<uint8>(Work::Kill) || data.work == static_cast<uint8>(Work::Loot))
    {
        if (!SeekTarget(data, QUEST_SCAN_YARDS, only))
            return false;
        // Choosing the next target takes a moment (questing WQ55): the bot goes for it at its next check, exactly then
        botAI->SetThinkDelay(urand(TARGET_THINK_MIN_MS, TARGET_THINK_MAX_MS));
        return true;
    }
    return false;
}

namespace
{
// Whether a ready quest's hand-in fails for the bags alone (questing WQ18b): the game would reward it but for the room
// its reward needs (CanRewardQuest with a reward). Since WQ43 the turn-in makes room first (MakeRoomForHandIn), so at
// the order's end this holds only when the stacks the bot may destroy could not cover the reward
bool BagsRefuseHandIn(Player* bot, uint32 questId)
{
    Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
    return quest && bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE && bot->CanRewardQuest(quest, false) &&
           !bot->CanRewardQuest(quest, 0, false);
}

// questing WQ20: the order's ask of the bot: where it stands, its level, and whether it walks to the place (before the
// arrival the way's allowance applies, QuestFieldExec::OnOrder); questing-2 QS25b: its run speed, for the pick's walk
Planner::QuestFieldExec::PickAsk OrderAsk(Player const* bot, NewRpgInfo::DoQuest const& data)
{
    Planner::QuestFieldExec::PickAsk ask{bot->GetPositionX(), bot->GetPositionY()};
    ask.onWay = data.order && !data.order->arrivedAt;
    ask.runSpeed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    return ask;
}

// Questing-2 QS25a: a target as the node targets key it: its kind and its spawn (0: summoned)
std::pair<Planner::FieldKind, uint32> SpawnOf(WorldObject const* target)
{
    if (Creature const* const creature = target->ToCreature())
        return {Planner::FieldKind::Creature, creature->GetSpawnId()};
    if (GameObject const* const go = target->ToGameObject())
        return {Planner::FieldKind::Object, go->GetSpawnId()};
    return {Planner::FieldKind::Creature, 0};
}

// Questing-3 QT29: the target a look gave an arrived field order is not of its place (QuestFieldExec::OffPlace): one
// row per such target, its yards from the order's point
void LogOffPlace(Player* bot, NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun& run = *data.order;
    if (!WorldLog::Active() || data.targetGuid.IsEmpty() || data.targetGuid.GetRawValue() == run.offPlace)
        return;
    WorldObject const* target = ObjectAccessor::GetCreature(*bot, data.targetGuid);
    if (!target)
        target = ObjectAccessor::GetGameObject(*bot, data.targetGuid);
    if (!target)
        return;
    auto const [kind, spawn] = SpawnOf(target);
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    Planner::QuestOrder const& order = run.order;
    if (!Planner::QuestFieldExec::OffPlace(order, Planner::QuestFieldExec::ViewOf(nodes.get()), OrderAsk(bot, data),
                                           kind, spawn, target->GetMapId(), target->GetPositionX(),
                                           target->GetPositionY()))
        return;
    run.offPlace = data.targetGuid.GetRawValue();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "off_node",
                       kind == Planner::FieldKind::Object ? "object" : "creature",
                       std::hypot(target->GetPositionX() - order.x, target->GetPositionY() - order.y),
                       {{"node", static_cast<float>(order.node)}, {"entry", static_cast<float>(target->GetEntry())}},
                       data.questId);
}
}  // namespace

bool NewRpgDoQuestAction::SkipListed(NewRpgInfo::DoQuest& data, WorldObject const* target) const
{
    std::string_view const cause = UnreachedSpawns::CauseOf(target);
    if (cause.empty())
        return false;
    float const offSpawn = UnreachedSpawns::YardsFromSpawn(target);
    if (!::GoTo::ListedRefusal(cause, offSpawn))
        return false;
    uint32 const spawn = UnreachedSpawns::SpawnOf(target);
    uint64 const key = (target->ToGameObject() ? uint64(1) << 32 : 0) | spawn;
    if (std::find(data.listedSkipped.begin(), data.listedSkipped.end(), key) == data.listedSkipped.end())
    {
        data.listedSkipped.push_back(key);
        // not the file's Trace: a skip is no step of the executor, so it chains no next one
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "skip_unreached", cause, offSpawn,
                           {{"spawn", static_cast<float>(spawn)}, {"entry", static_cast<float>(target->GetEntry())}},
                           data.questId);
    }
    return true;
}

bool NewRpgDoQuestAction::OnOrder(NewRpgInfo::DoQuest const& data, WorldObject const* target,
                                  Planner::NodeTargets const* nodes) const
{
    if (!data.order)
        return true;
    auto const [kind, spawn] = SpawnOf(target);
    return Planner::QuestFieldExec::OnOrder(data.order->order, Planner::QuestFieldExec::ViewOf(nodes),
                                            OrderAsk(bot, data), kind, spawn, target->GetMapId(),
                                            target->GetPositionX(), target->GetPositionY());
}

namespace
{
// Questing-3 QT30 (QT.12): a look that found no target. Where it saw the order's node empty
// (QuestFieldExec::SeesEmpty; the loot value is read only for a look that would report), the node is reported once
// per emptiness: the planner remembers it and is asked at once (Planner::NodeSeenEmpty), with one `seen_empty`
// decision row
void NoteEmptyLook(PlayerbotAI* botAI, Player* bot, NewRpgInfo::DoQuest& data, float yards)
{
    Planner::QuestOrderRun& run = *data.order;
    uint32 const now = getMSTime();
    if (!Planner::QuestFieldExec::SeesEmpty(run, yards, now, bot->IsInCombat()) ||
        botAI->GetAiObjectContext()->GetValue<bool>("has available loot")->Get())
        return;
    uint32 const quiet = Planner::QuestFieldExec::QuietMs(run, now);
    Planner::QuestFieldExec::ReportEmpty(run, now);
    if (!Planner::NodeSeenEmpty(botAI, run))
        return;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "seen_empty",
                       Planner::QuestOrderWordName(run.order.word), static_cast<float>(run.order.node),
                       {{"yards", yards}, {"quiet_s", quiet / static_cast<float>(IN_MILLISECONDS)}}, data.questId);
}

// Questing-3 QT32 (QT.20): the order's open explore needs (only: that one need, else every need) whose quest has not
// explored yet, at their area triggers: the index's objective target, the core's trigger. O(open needs)
std::vector<Planner::QuestFieldExec::TriggerSpot> TriggerSpots(Player* bot, Planner::QuestOrderRun const& run,
                                                               std::size_t only)
{
    std::vector<Planner::QuestFieldExec::TriggerSpot> spots;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return spots;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    bool const one = only < run.open.size();
    for (std::size_t need = one ? only : 0; need < (one ? only + 1 : run.open.size()); ++need)
    {
        Planner::QuestOrderOpen const& open = run.open[need];
        Planner::QuestRecord const* record = index->Find(open.quest);
        Quest const* quest = sObjectMgr->GetQuestTemplate(open.quest);
        auto const status = bot->getQuestStatusMap().find(open.quest);
        if (!record || !quest || status == bot->getQuestStatusMap().end() ||
            open.objective >= Planner::QuestExec::ObjectiveCount(*record))
            continue;
        Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, open.objective);
        if (Planner::QuestExec::WorkOf(objective, team) != Planner::QuestExec::Work::Explore ||
            !SlotOpen(quest, status->second, Planner::POI_NONE))
            continue;
        if (AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(objective.target))
            spots.push_back({static_cast<uint32>(need), objective.target, trigger->map, trigger->x, trigger->y});
    }
    return spots;
}

// QT32: an arrived field order names each open explore need it works (WorksTrigger), so a night counts those that end
// without entering the trigger (config/wlog-checks/questing.sql)
void NoteExploreNeeds(Player* bot, Planner::QuestOrderRun const& run, float yards)
{
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    float const reach = Planner::QuestFieldExec::ViewOf(nodes.get()).reachYards;
    for (Planner::QuestFieldExec::TriggerSpot const& spot : TriggerSpots(bot, run, run.open.size()))
        if (Planner::QuestFieldExec::WorksTrigger(spot, run.open, run.order, reach))
            Trace(bot, "explore_need", "order", yards, run.open[spot.need].quest,
                  {{"trigger", static_cast<float>(spot.trigger)}, {"node", static_cast<float>(run.order.node)}});
}

// questing-4 QU18: the trip's giver rule may have skipped the very ender the order goes to; whether one did
bool DropOrderEnderSkips(PlayerbotAI* botAI, Planner::QuestOrder const& order)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;
    auto const isEnder = [&index](ObjectGuid const& giver, uint32 questId)
    {
        Planner::QuestRecord const* const record = index->Find(questId);
        return record && std::any_of(record->enders.begin(), record->enders.end(),
                                     [&index, &giver](uint32 at)
                                     {
                                         return at < index->places.size() &&
                                                index->places[at].entry == giver.GetEntry() &&
                                                index->places[at].isObject == giver.IsGameObject();
                                     });
    };
    return Planner::QuestFieldExec::DropEnderSkips(botAI->rpgMemos.skippedQuestGivers, order, isEnder) > 0;
}
}  // namespace

bool NewRpgDoQuestAction::DoOrder(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun& run = *data.order;
    uint32 const now = getMSTime();
    // Planner PN46: each part of the step is a PerfMonitor row, one after the other, so a [Stall] names the part it
    // sat in (StallRecord.h); the look has its own two rows, outside every part
    std::optional<PerfMonitorScope> part;
    auto const partRow = [&part](char const* name)
    { part.emplace(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr); };
    partRow("quest exec danger");
    // Awareness AS13 (AS.29): a flight does not end the order; the danger awareness raised while it ran does, `danger`,
    // read at every step of the order out of combat (its walk, wait and engage alike: a bot fleeing on its way to the
    // target never reaches the engage while the danger lasts; ASL1). AwarenessRules::DangerEndsOrder is the rule
    if (!bot->IsInCombat())
    {
        // Awareness AS18c (AS.33, AS.55): the walk found no way round a creature (Steering::TakeBlocked): with no trip
        // under it the order ends `danger`, awareness's `way_blocked` (a trip takes it as a stretch it gave up)
        bool const blocked = !botAI->GetTravel().Trip() && Steering::TakeBlocked(botAI);
        // AS.65: a walk to a held target passes that target over and the next look picks another; the order ends only
        // at the third in one order (AwarenessRules::PassesBlocked) or on a walk to its place
        if (blocked)
        {
            if (blockedOrderAt != run.startedAt)
            {
                blockedOrderAt = run.startedAt;
                blockedPasses = 0;
            }
            bool const toTarget = data.walkToTarget && !data.targetGuid.IsEmpty();
            if (AwarenessRules::PassesBlocked(toTarget, blockedPasses))
            {
                PassOver(data, "way_blocked");
                return true;
            }
        }
        if (blocked)
            Awareness::RaiseOrderDanger(botAI, AwarenessRules::DangerCause::WayBlocked, run.startedAt);
        Awareness::AfterFlight const after = Awareness::ReadAfterFlight(botAI);
        if (blocked || AwarenessRules::DangerEndsOrder(after.danger, GetMSTimeDiffToNow(after.dangerMs),
                                                       GetMSTimeDiffToNow(run.startedAt), false))
        {
            Planner::QuestOrderEnd const end = Planner::QuestOrderEnd::Danger;
            // Awareness AS33: the event this order ends on ends no other (AwarenessRules::SpendOrderDanger)
            Awareness::SpendOrderDanger(botAI);
            NewRpgHelpers::StandFromOrderWait(botAI, Planner::QuestOrderEndName(end));
            ClearTarget(data);
            RpgStatus::End(botAI, Planner::QuestFieldExec::OutcomeOf(end), {.word = Planner::QuestOrderEndName(end)});
            return true;
        }
    }
    // Awareness AS13 (AS.38): after a survived flight the pass-overs of the moment are looked at again, the look due
    // (ASL1: a look that ends the relook and forgets none writes `relook dropped`, where the bot stands to the stretch)
    if (data.relookAt)
    {
        bool const flight = Awareness::ReadAfterFlight(botAI).flight;
        if (std::size_t const forgotten =
                Planner::QuestExec::Relook(data.relook, data.relookAt, data.passed, flight, now))
        {
            if (data.targetGuid.IsEmpty())
                data.lastScan = 0;
            Trace(bot, "relook", "flight", static_cast<float>(forgotten), data.questId);
        }
        else if (!data.relookAt)
            Trace(bot, "relook", "dropped", 0.0f, data.questId, StretchAlternatives(botAI, flight));
    }
    partRow("quest exec arrival");
    // The held target's objective closed (its count met, its quest complete or gone): it is let go
    if (!data.targetGuid.IsEmpty() && !PickOpen(bot, data))
        ClearTarget(data);
    // A held target is work found: the dry clock waits while the bot works one
    if (!data.targetGuid.IsEmpty())
        run.lastFound = Planner::QuestFieldExec::Stamp(now);
    float yards = bot->GetDistance(data.pos);
    // Questing-2 QS25a (QS.23): a field order at a node arrives within the node's reach plus 50 yd of its point, every
    // other aim at the aim (QuestFieldExec::ArrivesNow); the stay counts from there, a node order's dry clock from its
    // point or a find (QuietMs)
    if (Planner::QuestFieldExec::ArrivesNow(run, yards))
    {
        if (yards <= Planner::QuestFieldExec::POINT_YARDS)
            ResetWalk(data);
        run.arrivedAt = Planner::QuestFieldExec::Stamp(now);
        Planner::NoteProgress(botAI);  // questing-4 QU35: an arrival is progress (the stall net)
        Trace(bot, "place_reached", "order", yards, data.questId,
              {{"open", static_cast<float>(run.open.size())}, {"credits", static_cast<float>(run.wayCredits)}});
        NoteExploreNeeds(bot, run, yards);
        // As SkipApproachedGiver: the value answers anew on its next read, not at its next turn
        if (DropOrderEnderSkips(botAI, run.order))
            context->GetValue<ObjectGuid>("new rpg quest giver")->Reset();
    }
    // Planner PN44 (PN.50): an arrived field order at a node waits at a place drawn among its sought entries' spawns,
    // not at the node's point: from the arrival on its yards are to that place, in the plane, so the first stand
    // (pointAt), the empty look, the walk and the sit are all at it. Without a place, the node's point as before
    if (Planner::QuestFieldExec::DrawsPlace(run))
        NewRpgInternal::DrawWaitPlace(bot, data, false);
    if (run.waitSpot)
        yards = bot->GetExactDist2d(run.waitX, run.waitY);
    if (Planner::QuestFieldExec::PointNow(run, yards))
    {
        run.pointAt = Planner::QuestFieldExec::Stamp(now);
        Trace(bot, "point_reached", "order", yards, data.questId,
              {{"node", static_cast<float>(run.order.node)},
               {"since_s", (now - run.arrivedAt) / static_cast<float>(IN_MILLISECONDS)}});
    }
    if (Planner::QuestFieldExec::PlaceNow(run, yards))
        run.placeAt = Planner::QuestFieldExec::Stamp(now);
    // Questing WQ43 (L4): a bot still closing on its aim, between its fights, restarts the walk's bound
    Planner::QuestFieldExec::NoteCloser(run, yards, now);
    partRow("quest exec end");
    // The order's own end (QuestFieldExec::End); of its ends only no_ender writes failure rows, and a hand-in the
    // bags refuse is none: the end names the bags (NameEnd, questing WQ18b)
    if (std::optional<Planner::QuestOrderEnd> const found =
            Planner::QuestFieldExec::End(run, now, !data.targetGuid.IsEmpty()))
    {
        // nor is one whose ender stands elsewhere in the field (part 4): no_ender is said at the ender
        std::function<bool(uint32)> elsewhere = [](uint32) { return false; };
        if (*found == Planner::QuestOrderEnd::NoEnder)
            elsewhere = NewRpgInternal::OrderEnderElsewhere(bot, run.order);
        // Planner PT5: nor is one whose ender is away (dead or despawned, a respawn pending): no row, held for the
        // respawn
        Planner::QuestOrderEnd const end = Planner::QuestFieldExec::NameEnd(
            run, *found, [this](uint32 questId) { return BagsRefuseHandIn(bot, questId); }, elsewhere,
            [this](uint32 questId) { return NewRpgInternal::NoteEnderAway(botAI, questId); });
        // Awareness AS13 (AS.37): a quiet that ended with every candidate left (QuietEnd's danger) is awareness's
        // `no_target`, raised for this order (one event and one `Retreat danger` row per order); the order ends on it
        if (end == Planner::QuestOrderEnd::Danger)
        {
            Awareness::RaiseOrderDanger(botAI, AwarenessRules::DangerCause::NoTarget, run.startedAt);
            Awareness::SpendOrderDanger(botAI);
        }
        NewRpgHelpers::StandFromOrderWait(botAI, Planner::QuestOrderEndName(end));
        ClearTarget(data);
        RpgStatus::End(botAI, Planner::QuestFieldExec::OutcomeOf(end), {.word = Planner::QuestOrderEndName(end)});
        return true;
    }
    using Planner::QuestFieldExec::OrderStep;
    if (Planner::QuestFieldExec::StepOf(!data.targetGuid.IsEmpty(), yards) == OrderStep::Target)
    {
        partRow("quest exec engage");
        NewRpgHelpers::StandFromOrderWait(botAI, "target");
        // Groups-guilds WS17f (WS.49): a target taken at the group's spot keeps the member's busy mark (the spot does
        // not move while one is busy there), renewed every SPOT_RENEW_MS
        if (spotBusyMs && getMSTimeDiff(spotBusyMs, now) >= SPOT_RENEW_MS)
        {
            spotBusyMs = std::max<uint32>(now, 1);
            QuestGroupBoard::Instance().NoteSpotBusy(bot->GetGUID().GetRawValue(), run.order.node);
        }
        ObjectGuid const target = data.targetGuid;
        bool const engaged = EngageHeld(data);
        // PN48 fix (QuestFieldExec::YieldOf): a held target whose approach waits on a trip lets the trip step; the
        // engage may have ended the status or let the target go, so the data is read again
        if (auto* still = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data); still && still->targetGuid == target)
            still->tripCarried = ApproachByTrip(target) ? target : ObjectGuid::Empty;
        return engaged;
    }
    part.reset();
    // A target let go makes the next look due at once (ClearTarget), so one in sight is taken before a step to the aim
    bool const look = Planner::QuestFieldExec::LookDue(data.lastScan, GetMSTimeDiffToNow(data.lastScan));
    if (look)
    {
        data.lastScan = getMSTime();
        if (LookOrder(data))
        {
            // The picked need's seek can end the status (a use that really fails): the order is gone then, and the
            // stand-up after a check stands a seated bot (PlayerbotAI::DoNextAction)
            if (auto* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data); doing && doing->order)
            {
                doing->order->lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
                LogOffPlace(bot, *doing);
                NewRpgHelpers::StandFromOrderWait(botAI, "target");
            }
            return true;
        }
    }
    // Groups-guilds WS17f (WS.49): at its group's held stop a member walks to the group's spot, or stands there while
    // another is busy with nothing in reach of it or its party is not there yet (its last look's answer). Before the
    // trip's turn: the answer ends the order's own trip to elsewhere (round 9, QuestFieldExec::SpotEndsTrip)
    if (StepToSpot(data))
        return true;
    // Planner PN48 (PN.56): on the order's trip a look that holds nothing ends the pass (no wait, trigger, empty look
    // or walk): the trip is the walk, and its follower steps on (QuestFieldExec::YieldOf)
    if (botAI->GetTravel().Trip())
        return false;
    // Awareness AW54d (DP.23): a look that left a creature and holds none waits aside or ends the order (awareness's
    // NewRpgQuestWait.cpp); else nothing was left. AS33 (AS32 fault 1b): asked before the trigger's walk, since an
    // open wait holds every step to the aim, a trigger's too; a node whose look left a creature is not reported empty
    partRow("quest exec aside");
    if (WaitAside(data))
        return true;
    // Questing-3 QT32 (QT.20): none in sight, the trigger of an open explore need is walked into before the node is
    // reported empty
    if (WorkTrigger(data, look))
    {
        NewRpgHelpers::StandFromOrderWait(botAI, "trigger");
        return true;
    }
    if (look)
        NoteEmptyLook(botAI, bot, data, yards);
    // None in sight: to the aim (travel's walk), arrived or not (QS25a); only there the bot sits out the wait (QS7a;
    // the user, 2026-11-28). A node seen empty asks the planner at once (QT30); the order's dry end gives the choice
    // back to it where no plan answered or the wait it paid for brought nothing. PN44: the aim of an arrived field
    // order at a node is its drawn place, and a sit there that lasted its length walks on to the next place
    float const atYards = Planner::QuestFieldExec::WaitYards(run);
    if (Planner::QuestFieldExec::StepOf(false, yards, atYards) == OrderStep::ToAim)
    {
        WorldPosition const aim =
            run.waitSpot ? WorldPosition(bot->GetMapId(), run.waitX, run.waitY, run.waitZ) : data.pos;
        partRow("quest exec walk");
        return WalkOn(data, aim, yards, false, 0, atYards);
    }
    partRow("quest exec sit");
    if (data.walkDest != WorldPosition())
        ResetWalk(data);
    // Planner-3 PV7 (PV.2): a bot waiting here for its target's respawn asks another waiting for it to group, so the
    // one kill credits both (the camp trigger's cause spawn), only at a look: its campLookMs is the Tap ask's too
    if (look && Planner::QuestFieldExec::AwaitsRespawn(run))
        NewRpgInternal::SpawnTrigger(botAI, bot, run, campLookMs);
    // WS17f: a member at its group's spot stays there; the spot moves with the group's takes (MoveSpot)
    if (run.waitSpot != NewRpgInternal::GROUP_SPOT_PLACE && Planner::QuestFieldExec::MovesOn(run, now))
    {
        NewRpgHelpers::StandFromOrderWait(botAI, "move");
        NewRpgInternal::DrawWaitPlace(bot, data, true);
        return true;
    }
    NewRpgInternal::SitOut(bot, run, data.questId, yards);
    return false;
}

bool NewRpgDoQuestAction::LookOrder(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestFieldExec::Candidate;
    Planner::QuestOrderRun const& run = *data.order;
    if (run.seeks.empty())
        return false;
    // The look's grid searches and its pick, two rows (PN45)
    std::optional<PerfMonitorScope> scanRow;
    scanRow.emplace(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "quest exec look scan") : nullptr);
    // One look per kind over the entries of every open need
    std::vector<uint32> creatureEntries;
    std::vector<uint32> objectEntries;
    for (Planner::QuestOrderSeek const& seek : run.seeks)
        (seek.object ? objectEntries : creatureEntries).push_back(seek.entry);
    for (std::vector<uint32>* entries : {&creatureEntries, &objectEntries})
    {
        std::sort(entries->begin(), entries->end());
        entries->erase(std::unique(entries->begin(), entries->end()), entries->end());
    }
    float const range = std::min(QUEST_SCAN_YARDS, sPlayerbotAIConfig.SightDistance);
    uint32 const mapId = bot->GetMapId();
    std::vector<Candidate> candidates;
    // Questing-2 QS25b: each candidate carries its kind's worth to the bot (the values of its last count)
    std::shared_ptr<Planner::QuestFields::KillValues const> const values = botAI->planner.killValues;
    auto const add =
        [&run, &candidates, &values, mapId](uint32 entry, bool object, uint64 guid, uint32 spawn, float x, float y)
    {
        Planner::FieldKind const kind = object ? Planner::FieldKind::Object : Planner::FieldKind::Creature;
        float const value = values ? values->Of(kind, entry) : 0.0f;
        for (Planner::QuestOrderSeek const& seek : run.seeks)
            if (seek.entry == entry && seek.object == object)
                candidates.push_back(
                    {seek.need, kind, guid, mapId, x, y, Planner::TargetJudgement::Unasked, spawn, entry, value});
    };
    if (!creatureEntries.empty())
    {
        std::list<Creature*> creatures;
        bot->GetCreatureListWithEntryInGrid(creatures, creatureEntries, range);
        Creature* passedOver = nullptr;  // groups and guilds WS13c: the first target another tapped
        for (Creature* creature : creatures)
            if (creature->IsInWorld() && creature->IsAlive())
            {
                // before the passed ones: a target the bot held passes over (invalid) once another taps it
                if (creature->hasLootRecipient() && !creature->isTappedBy(bot))
                {
                    passedOver = passedOver ? passedOver : creature;
                    continue;
                }
                if (Planner::QuestExec::Remembered(data.passed, creature->GetGUID()) || SkipListed(data, creature))
                    continue;
                add(creature->GetEntry(), false, creature->GetGUID().GetRawValue(), creature->GetSpawnId(),
                    creature->GetPositionX(), creature->GetPositionY());
            }
        // Groups and guilds WS16d-2, the camp trigger's cause tap (WS.41): the pass-over of a target another tapped
        if (passedOver)
            CampTrigger(botAI, bot, passedOver, QuestGroupBoard::Trigger::Tap, campLookMs);
    }
    if (!objectEntries.empty())
    {
        std::list<GameObject*> objects;
        bot->GetGameObjectListWithEntryInGrid(objects, objectEntries, range);
        for (GameObject* go : objects)
            if (go->isSpawned() && !Planner::QuestExec::Remembered(data.passed, go->GetGUID()) &&
                !Planner::QuestExec::Remembered(data.sightLeft, go->GetGUID()) && !SkipListed(data, go))
                add(go->GetEntry(), true, 0, go->GetSpawnId(), go->GetPositionX(), go->GetPositionY());
    }
    // Groups-guilds WS17f (WS.49): at the group's held stop, arrived or on its way, the look keeps to the group's spot
    // (QuestFieldExec::SpotAnswer): Take, only the candidates within helpYards of it (the seek of the picked kind asks
    // the same, spotWord for this look's picks); Move, any, and the spot goes to the take; Walk and Stay take none
    // (StepToSpot). Targets seen but kept from are a find: a member waiting on the others' fight is not dry
    bool const seen = !candidates.empty();
    // Planner-3 PV7 (PV6 review): a living target of a need's quest starts that quest's empty round anew
    if (seen && botAI->planner.goals && !botAI->planner.goals->aside.rounds.empty())
        for (std::size_t need = 0; need < run.open.size(); ++need)
            if (std::any_of(candidates.begin(), candidates.end(),
                            [need](Planner::QuestFieldExec::Candidate const& found) { return found.need == need; }))
                Planner::QuestAside::NoteAlive(botAI->planner.goals->aside, run.open[need].quest);
    spotBusyMs = 0;  // the look holds no target: ReadSpot let its mark lapse
    std::optional<Planner::QuestFieldExec::SpotChoice> const spot =
        NewRpgInternal::AskSpot(bot, *data.order, candidates, data.questId);
    spotWord = spot ? static_cast<uint8>(1 + static_cast<uint8>(spot->word)) : 0;
    spotNode = run.order.node;
    spotX = spot ? spot->x : 0.0f;
    spotY = spot ? spot->y : 0.0f;
    if (spot && (spot->word == SpotWord::Walk || spot->word == SpotWord::Stay))
    {
        if (seen)
            data.order->lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
        else if (spot->word == SpotWord::Stay)
            spotWord = 0;  // nothing in sight at the spot: the order's own empty look and walk
        return false;
    }
    scanRow.reset();
    PerfMonitorScope const pickRow(
        PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "quest exec look pick") : nullptr);
    Planner::QuestFieldExec::PickAsk const ask = OrderAsk(bot, data);
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();  // QS25a: once per look
    Planner::QuestFieldExec::NodeView const view = Planner::QuestFieldExec::ViewOf(nodes.get());
    // Questing-2 QS16a: the creature a pick would return is asked of awareness first (Judge), in the pick's order
    // (QS25b: the most worth per second first), and one it leaves gives way to the next
    auto const judge = [this, &data](Candidate const& candidate)
    {
        Creature* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(candidate.guid));
        return creature ? Judge(data, creature) : Planner::TargetJudgement::Unknown;
    };
    // The picked candidate's need becomes the executor's quest and objective, and that objective's own seek holds the
    // target of the picked kind (QS25b; its checks are the one-quest executor's); a kind of a need that seek refuses
    // is left for this look
    while (std::optional<std::size_t> const at =
               Planner::QuestFieldExec::PickJudged(candidates, run.open, run.order, view, ask, judge))
    {
        uint32 const need = candidates[*at].need;
        uint32 const entry = candidates[*at].entry;
        float const atX = candidates[*at].x;
        float const atY = candidates[*at].y;
        if (PickNeed(data, need) && SeekHeld(data, entry))
        {
            // WS17f: the take at the spot marks the member busy there; a Move takes the spot along (spotX, spotY: the
            // spot the held target's switch keeps to, SeekTarget)
            if (spot && spot->word == SpotWord::Move)
            {
                // round 10: the spot keeps the held target's height (SeekHeld's targetPos), else the mover's ground
                bool const atTarget = !data.targetGuid.IsEmpty() && data.targetPos.GetExactDist2d(atX, atY) < 1.0f;
                float const ground = bot->GetMapHeight(atX, atY, bot->GetPositionZ());
                float const atZ =
                    atTarget ? data.targetPos.GetPositionZ() : (ground > INVALID_HEIGHT ? ground : bot->GetPositionZ());
                NewRpgInternal::MoveSpot(bot, run, atX, atY, atZ, data.questId);
                spotX = atX;
                spotY = atY;
            }
            else if (spot)
                QuestGroupBoard::Instance().NoteSpotBusy(bot->GetGUID().GetRawValue(), run.order.node);
            spotBusyMs = spot ? std::max<uint32>(getMSTime(), 1) : 0;
            spotWord = 0;
            return true;
        }
        std::erase_if(candidates, [need, entry](Candidate const& candidate)
                      { return candidate.need == need && candidate.entry == entry; });
    }
    spotWord = 0;
    return false;
}

bool NewRpgDoQuestAction::PickNeed(NewRpgInfo::DoQuest& data, uint32 const need)
{
    Planner::QuestOrderRun const& run = *data.order;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index || need >= run.open.size())
        return false;
    Planner::QuestOrderOpen const& open = run.open[need];
    Planner::QuestRecord const* record = index->Find(open.quest);
    Quest const* quest = sObjectMgr->GetQuestTemplate(open.quest);
    if (!record || !quest || open.objective >= Planner::QuestExec::ObjectiveCount(*record))
        return false;
    // As the step function maps an objective (NextQuestStep): its log slot, its work, its place key (area 0: the
    // order's place is the field, not one of the objective's areas)
    Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, open.objective);
    data.quest = quest;
    data.questId = open.quest;
    data.objectiveIdx = objective.poiIndex;
    data.work = static_cast<uint8>(Planner::QuestExec::WorkOf(objective, static_cast<uint8>(bot->GetTeamId())));
    data.place = Planner::QuestExec::Key(open.objective, 0);
    return true;
}

bool NewRpgDoQuestAction::ValidTarget(NewRpgInfo::DoQuest& data, Creature* creature,
                                      Planner::NodeTargets const* nodes) const
{
    // Open (alive, not tapped by another: its kill would bring no credit, not friendly) and not passed over
    if (!SoughtTarget::Open(bot, creature) || Planner::QuestExec::Remembered(data.passed, creature->GetGUID()))
        return false;
    // WT35g: what a use brought forth is killed when it is hostile; a neutral one the use made (a cured beast) is left
    if ((data.work == static_cast<uint8>(Planner::QuestExec::Work::Use) ||
         data.work == static_cast<uint8>(Planner::QuestExec::Work::Cast)) &&
        !bot->IsHostileTo(creature))
        return false;
    if (SkipListed(data, creature))
        return false;
    // questing WQ20: on an order a creature the order does not take (QuestFieldExec::OnOrder: before the arrival not
    // of its place and beyond the way's allowance) is left, though nearer than the one the look picked
    if (!OnOrder(data, creature, nodes))
        return false;
    // A test's nofight bot is immune to NPCs, so it can attack none: it still holds the objective's creature and its
    // attack is refused, so the order runs without progress (the give-up case, WT35c) instead of finding no target
    return !TestConstraints::StartsFights(botAI->testConstraints) || bot->IsValidAttackTarget(creature);
}

bool NewRpgDoQuestAction::SeekTarget(NewRpgInfo::DoQuest& data, float maxYards, uint32 only, bool switching)
{
    Quest const* quest = data.quest;
    int32 const slot = data.objectiveIdx;
    // A loot objective: the creatures its item drops from (QuestIndex.h SeekEntries); a kill or a chain's kill step:
    // KillEntries (WT35g: the creatures whose kill credits an unspawned objective, what an event's use summons)
    std::vector<uint32> entries;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    if (record && objective < Planner::QuestExec::ObjectiveCount(*record))
    {
        Planner::QuestObjective const& work = Planner::QuestExec::ObjectiveAt(*record, objective);
        entries = data.work == static_cast<uint8>(Planner::QuestExec::Work::Loot)
                      ? work.seek
                      : Planner::QuestExec::KillEntries(work);
    }
    if (entries.empty() && quest && slot >= 0 && slot < QUEST_OBJECTIVES_COUNT && quest->RequiredNpcOrGo[slot] > 0)
        entries.push_back(static_cast<uint32>(quest->RequiredNpcOrGo[slot]));
    Planner::QuestFieldExec::Narrow(entries, only,
                                    data.order && data.work == static_cast<uint8>(Planner::QuestExec::Work::Loot));
    if (entries.empty())
        return false;

    float const range = std::min({maxYards, QUEST_SCAN_YARDS, sPlayerbotAIConfig.SightDistance});
    std::size_t candidates = 0;
    // Questing-2 QS16a, awareness AW54 (AW.38): of the valid ones nearest first, one Judge does not ask about (Unasked:
    // friendly, an idle critter) is taken as before when nothing nearer is asked; else awareness's pick over the asked
    // ones nearer than it, at most PICK_CANDIDATES, one class and no wait. When the pick takes none, Judge on each
    // keeps the left rows and the order's judgements, and the unasked one is taken
    std::shared_ptr<Planner::NodeTargets const> const nodes = data.order ? Planner::Nodes() : nullptr;  // QS25a: once
    // Groups-guilds WS17f (WS.49): a look kept to the group's spot (LookOrder's Take) seeks within helpYards of it, and
    // so does the switch of a target taken at the spot (EngageHeld's look on its way; run 7: a member walking to a spot
    // target switched to one 63 yd from the spot)
    bool const spotHeld = spotBusyMs && !data.targetGuid.IsEmpty() && data.order && spotNode == data.order->order.node;
    bool const atSpot = spotHeld || spotWord == 1 + static_cast<uint8>(Planner::QuestFieldExec::SpotWord::Take);
    auto const valid = [this, &data, &nodes, atSpot](Creature* creature)
    {
        return ValidTarget(data, creature, nodes.get()) &&
               (!atSpot || std::hypot(creature->GetPositionX() - spotX, creature->GetPositionY() - spotY) <=
                               AwarenessRules::STRENGTH.helpYards);
    };
    std::vector<Creature*> asked;
    Creature* unasked = nullptr;
    auto const collect = [this, &asked, &unasked](Creature* creature)
    {
        if (bot->IsFriendlyTo(creature) || (creature->IsCritter() && !creature->IsInCombat()))
        {
            unasked = creature;
            return true;
        }
        asked.push_back(creature);
        return asked.size() >= ORDERED_CANDIDATES;
    };
    SoughtTarget::Nearest(bot, entries, range, valid, collect, candidates);
    // Planner-3 PV4: the targets the bot can see at its own height first, from the awareness picture's sight and the
    // creature's height (no ray per candidate); one outside is held only after its approach found a way, below
    auto const tierOf = [this](Creature* creature) -> uint8
    {
        AwarenessRules::Picture const& picture = Awareness::Look(botAI);
        std::int16_t const at = AwarenessRules::SlotOf(picture, creature->GetGUID().GetRawValue());
        bool const known = at >= 0 && picture.units[at].known == AwarenessRules::Known::Seen;
        return Planner::QuestExec::TargetTier(known, known && picture.units[at].inSight,
                                              bot->GetPositionZ() - creature->GetPositionZ(), INTERACTION_DISTANCE);
    };
    Planner::QuestExec::OrderCandidates(asked, AwarenessRules::PICK_CANDIDATES, tierOf);
    if (switching)
        asked.erase(
            std::remove_if(asked.begin(), asked.end(), [&tierOf](Creature* creature) { return tierOf(creature) != 0; }),
            asked.end());
    Creature* target = nullptr;
    if (!asked.empty())
    {
        std::vector<Awareness::TargetOffer> offers;
        offers.reserve(asked.size());
        for (Creature* creature : asked)
            offers.push_back(Awareness::TargetOffer{creature->GetGUID().GetRawValue(), tierOf(creature)});
        Awareness::TargetPick const pick = Awareness::PickTarget(botAI, offers.data(), offers.size(), false);
        if (pick.answer.act == AwarenessRules::PickAct::Take)
            target = asked[pick.answer.index];
        else
            for (Creature* creature : asked)
                Judge(data, creature);
    }
    if (!target && !(switching && unasked && tierOf(unasked) != 0))
        target = unasked;
    if (!target)
        return false;
    float const targetYards = bot->GetDistance(target);

    data.targetGuid = target->GetGUID();
    data.targetPos =
        WorldPosition(bot->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
    data.engagedMs = 0;
    data.ticking = false;
    data.traced = static_cast<uint8>(data.traced & ~TRACED_ATTACK);
    data.attackCalls = 0;
    data.attackedAt = 0;
    // PV4: a target below, above or out of sight is held only when the approach's region search finds a way to it (the
    // search the walk's first tick would run); else it is passed over for the next look
    if (tierOf(target) != 0 &&
        Approach(data.targetGuid, INTERACTION_DISTANCE, false, false, data.SightAvoid()) == ::GoTo::Answer::Failed)
    {
        Trace(bot, "pass_over", "way", targetYards, data.questId, {{"entry", static_cast<float>(target->GetEntry())}});
        Planner::QuestExec::Remember(data.passed, data.passedNext, data.targetGuid);
        ClearTarget(data);
        data.lastScan = getMSTime();
        // It counts against the need as the walk's refused stand point would (WQ33). A lone quest's last refusal ends
        // the status and data with it: the look is over, and the caller returns at once
        bool const ends = !data.order && data.standRefusals + 1 == Planner::QuestFieldExec::STAND_REFUSALS;
        StandRefusal(data);
        return ends;
    }
    bool const seen = bot->IsWithinLOSInMap(target);
    LOG_DEBUG("playerbots", "[New RPG] {} holds quest target {} ({} yd) for quest {} objective {}", bot->GetName(),
              data.targetGuid.ToString(), targetYards, data.questId, data.objectiveIdx);
    // Groups-guilds WS17f: the target's x, y (alternatives 3, 4), so a hold reads against its group's spot row; round
    // 9: `spot` (alternative 5) what kept the seek, 1 the group's spot (a Take, or the switch of a spot take), 2 none
    // with the spot to follow the take (Move), 0 none (no spot: not a group's held stop, or no look)
    uint8 const kept =
        atSpot ? 1 : (spotWord == 1 + static_cast<uint8>(Planner::QuestFieldExec::SpotWord::Move) ? 2 : 0);
    Trace(bot, "hold", seen ? "los" : "no_los", targetYards, data.questId,
          {{"entry", static_cast<float>(target->GetEntry())},
           {"candidates", static_cast<float>(candidates)},
           {"x", target->GetPositionX()},
           {"y", target->GetPositionY()},
           {"spot", static_cast<float>(kept)}});
    return true;
}

bool NewRpgDoQuestAction::EngageTarget(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::Pause;
    // A fight or a pause holds the pursuit's clock, never restarts it (QuestExecRules.h); the combat actions fight
    bool const inCombat = bot->IsInCombat();
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    Pause const pause = Planner::QuestExec::Pursue(data.engagedMs, data.ticking, inCombat, sinceLast);
    if (pause != Pause::None)
        Trace(bot, "pause", pause == Pause::Combat ? "combat" : "gap", data.engagedMs / 1000.0f, data.questId,
              {{"entry", static_cast<float>(data.targetGuid.GetEntry())}, {"gap", sinceLast / 1000.0f}});
    if (inCombat)
        return false;
    data.lastEngage = getMSTime();

    Unit* unit = botAI->GetUnit(data.targetGuid);
    Creature* creature = unit ? unit->ToCreature() : nullptr;
    if (!creature || !creature->IsAlive())
    {
        ClearTarget(data);  // killed (its corpse goes to the loot) or gone: the log says whether it counted
        return true;
    }
    if (!ValidTarget(data, creature, data.order ? Planner::Nodes().get() : nullptr))
    {
        PassOver(data, "invalid");
        return true;
    }
    if (Planner::QuestExec::PursuitOver(data.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }

    if (creature->GetExactDist(data.targetPos) > QUEST_TARGET_MOVED_YARDS)
        data.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                       creature->GetPositionZ());
    float const yards = bot->GetDistance(creature);

    // A switch needs a target twice as close, so equally near creatures do not take turns; on an order only to one of
    // the held kind, which its pick chose by worth (questing-2 QS25b)
    if (yards > QUEST_ENGAGE_YARDS &&
        Planner::QuestFieldExec::LookDue(data.lastScan, GetMSTimeDiffToNow(data.lastScan)))
    {
        data.lastScan = getMSTime();
        ObjectGuid const held = data.targetGuid;
        if (SeekTarget(data, yards * 0.5f, data.order ? creature->GetEntry() : 0, true) && data.targetGuid != held)
            return true;
    }

    bool const inReach = yards <= QUEST_ENGAGE_YARDS;
    bool const inSight = inReach && bot->IsWithinLOSInMap(creature);
    // Planner-3 PV4: a kill or loot target reached and not seen (a use or cast has its own sight handling, QS29)
    bool const killOrLoot = data.work == static_cast<uint8>(Planner::QuestExec::Work::Kill) ||
                            data.work == static_cast<uint8>(Planner::QuestExec::Work::Loot);
    if (inReach && killOrLoot && Planner::QuestExec::BlindReached(yards, INTERACTION_DISTANCE, inSight))
    {
        PassOver(data, "sight");
        return true;
    }
    if (!inReach || !inSight)
        return WalkOn(data, data.targetPos, yards, true, creature->GetEntry(), INTERACTION_DISTANCE);
    // Questing-2 QS16a: the fight is asked once more as it begins (others may have come near since the hold): one
    // awareness leaves is passed over as a stalled one; an unknown answer keeps the hold's
    if (Judge(data, creature) == Planner::TargetJudgement::Left)
    {
        PassOver(data, "left");
        return true;
    }
    // Questing-2 QS28: the executor attacks only what the combat engine keeps; one it would drop at its first check
    // (in evade, fighting another's party, a critter whose attack did not start the fight) is passed over, or the
    // attack and the drop take turns at every check
    if (!AttackersValue::IsPossibleTarget(creature, bot))
    {
        PassOver(data, "invalid");
        return true;
    }
    ResetWalk(data);
    bool const dismounts = bot->IsMounted();  // the action's call on a mount only dismounts; the next one attacks
    bool const attacked = botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
    if (attacked)
        StandWorked(data);
    if (attacked && !dismounts && data.attackCalls < ATTACK_ROWS)
    {
        if (!data.attackedAt)
            data.attackedAt = std::max<uint32>(getMSTime(), 1);
        ++data.attackCalls;
        // Not Trace: an attack hands the bot to the combat engine, no step of the executor follows in this check
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "attack",
                           creature->IsCritter() ? "critter" : "creature", static_cast<float>(data.attackCalls),
                           {{"entry", static_cast<float>(creature->GetEntry())}}, data.questId);
    }
    if (!attacked && !(data.traced & TRACED_ATTACK))
    {
        data.traced |= TRACED_ATTACK;
        Trace(bot, "attack_refused", bot->IsMounted() ? "mounted" : "attack", yards, data.questId,
              {{"entry", static_cast<float>(creature->GetEntry())}});
    }
    return attacked;
}

bool NewRpgDoQuestAction::WalkOn(NewRpgInfo::DoQuest& data, WorldPosition const dest, float const yards,
                                 bool const toTarget, uint32 const id, float const reach)
{
    uint32 const questId = data.questId;
    bool const ender = !toTarget && bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE;  // WT35h: the turn-in's
    char const* const kind = toTarget ? "target" : (ender ? "ender" : "place");
    WorldLogFormat::Alternatives const where{
        {"x", dest.GetPositionX()}, {"y", dest.GetPositionY()}, {toTarget ? "entry" : "place", static_cast<float>(id)}};
    if (dest != data.walkDest || toTarget != data.walkToTarget)
    {
        ResetWalk(data);
        data.walkDest = dest;
        data.walkToTarget = toTarget;
        Trace(bot, "walk", kind, yards, questId, where);
    }
    bool const first = !data.lastWalk;
    uint32 const sinceLast = first ? 0 : GetMSTimeDiffToNow(data.lastWalk);
    data.lastWalk = getMSTime();
    // GoTo's own watch does not count a pause (its local piece's gap) and is longer than the executor's, which gives a
    // stalled walk up first
    if (Planner::QuestExec::WalkStalled(data.walkNearest, data.walkBest, data.walkStalledMs, first, sinceLast, yards,
                                        Steering::Walks(botAI)))
    {
        Trace(bot, "walk_stall", kind, yards, questId, where);
        if (toTarget)
            PassOver(data, "walk");
        else if (data.order && data.work == static_cast<uint8>(Planner::QuestExec::Work::Explore) && dest != data.pos)
        {
            // Questing-3 QT32: an order's walk into a trigger counts against its need as a target's walk does (WQ33)
            StandRefusal(data);
            ResetWalk(data);
        }
        else if (data.order || (ender ? !EnderStallTries(bot, data) : !StallTriesPlace(data)))
        {
            // The last usable ender or the objective's only place left: the walk starts again from here (a new walk
            // row and watch; GoTo's walk goes on); the order's give-up clock (TickPursuit) bounds it. An order's place
            // (questing WQ19a) is its only one: its own end (QuestFieldExec::End, `time`) bounds the walk
            ResetWalk(data);
        }
        else
        {
            Trace(bot, "place_tried", "walk", yards, questId,
                  {{"place", static_cast<float>(data.place)}, {"tried", static_cast<float>(data.tried.size() + 1)}});
            data.tried.push_back(data.place);
            LeavePlace(data);
            if (ender)
                data.objectiveIdx = -1;  // the turn-in goes on at the next ender (DoCompletedQuest)
        }
        return true;
    }
    if (toTarget)
    {
        // The held target's approach: a stand point the mesh does not carry (or the target gone) passes the target
        // over, as a stalled walk does; no other move is tried. A use refused for sight keeps away from its refused
        // points (QS29)
        ::GoTo::Answer const answer = Approach(data.targetGuid, reach, false, false, data.SightAvoid());
        if (answer != ::GoTo::Answer::Failed && data.walkStalledMs >= GOING_TRACE_MS && !(data.traced & TRACED_GOING))
        {
            data.traced |= TRACED_GOING;
            TraceGoing(data, answer == ::GoTo::Answer::There, yards, id);
        }
        if (answer == ::GoTo::Answer::Failed)
        {
            if (!(data.traced & TRACED_WALK))
            {
                data.traced |= TRACED_WALK;
                Trace(bot, "walk_refused", kind, yards, questId, where);
            }
            // The pass-over's inputs (WT68 fix, talk-q9663's second giver: no approach line before it): the reach, the
            // answer, the giver, and the record of failed attempts, whose refusal writes no line of its own
            LOG_DEBUG("playerbots",
                      "[New RPG] {} approach to {} (entry {}) for quest {}: answer Failed, reach {:.1f} yd, {:.0f} yd "
                      "away, failed-attempt record of {} entries",
                      bot->GetName(), data.targetGuid.ToString(), id, questId, reach, yards,
                      botAI->GetTravel().Failures().count);
            PassOver(data, "walk");
        }
        return true;
    }
    std::optional<bool> const away = Away(dest, reach);
    // GoTo's failed end ended the order (its Stuck row, the place refused, the status's typed end): data is gone, the
    // locals stay
    if (!std::holds_alternative<NewRpgInfo::DoQuest>(botAI->rpgInfo.data))
    {
        Trace(bot, "stuck", kind, yards, questId, where);
        return true;
    }
    return away.value_or(true);
}

// Planner-3 PV4: a walk to a target that gains nothing, once per walk: which branch of Approach answers for it, and
// whether that branch is this target's (`same`) and the status's own trip (`held`; `end_yd` bot to its end, `tgt_yd`
// its end to the target, -1 none)
void NewRpgDoQuestAction::TraceGoing(NewRpgInfo::DoQuest& data, bool there, float yards, uint32 entry)
{
    ApproachView const walk = ApproachState();
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    bool const held = trip && travel.TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus());
    WorldObject const* const object = botAI->GetWorldObject(data.targetGuid);
    char const* branch = "local";
    if (there)
        branch = "there";
    else if (bot->IsInFlight() || bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
        branch = "ride";
    else if (!walk.awaited.IsEmpty())
        branch = "await";
    else if (walk.byTrip)
        branch = "trip";
    bool const same = (walk.awaited.IsEmpty() ? walk.object : walk.awaited) == data.targetGuid;
    Trace(bot, "going", branch, yards, data.questId,
          {{"same", same ? 1.0f : 0.0f},
           {"held", held ? 1.0f : 0.0f},
           {"end_yd", held ? bot->GetExactDist(trip->dest) : -1.0f},
           {"tgt_yd", held && object ? trip->dest.GetExactDist2d(object) : -1.0f},
           {"entry", static_cast<float>(entry)}});
}

void NewRpgDoQuestAction::ResetWalk(NewRpgInfo::DoQuest& data)
{
    data.walkDest = WorldPosition();
    data.walkNearest = -1.0f;
    data.walkStalledMs = 0;
    data.lastWalk = 0;
    data.traced = static_cast<uint8>(data.traced & ~(TRACED_WALK | TRACED_GOING));
}

void NewRpgDoQuestAction::ClearTarget(NewRpgInfo::DoQuest& data)
{
    if (!data.targetGuid.IsEmpty())
    {
        if (Unit* unit = botAI->GetUnit(data.targetGuid))
            if (!unit->IsAlive())
                AI_VALUE(LootObjectStack*, "available loot")->Add(data.targetGuid);
        // A target let go: the next look is due at once. The seek's interval would make the check's next pass (the
        // work chain) walk to the place as if a look had found nothing
        data.lastScan = 0;
    }
    data.targetGuid = ObjectGuid::Empty;
    data.targetPos = WorldPosition();
    data.tripCarried = ObjectGuid::Empty;
    data.engagedMs = 0;
    data.ticking = false;
    data.attackCalls = 0;
    data.attackedAt = 0;
    data.actedAt = 0;
    data.selected = false;
    data.useTries = 0;
    data.useAskedAt = 0;
    data.usePending = false;
    data.sightPoints = 0;  // QS29: per hold; the left set stays for the status
    data.repointAt = 0;
    ResetWalk(data);
}

// Questing-2 QS16a (DP.23, INTERFACE.md 3.8): awareness's judgement of a creature the bot would fight; a friendly
// one is not asked. A left one (strong, many) writes `decision target left <reason>` at most once per creature and
// minute, as the grind does (GrindTargetValue::Takes), and on an order counts (QuestFieldExec::NoteJudged: an order
// whose every target is left ends danger). One the picture does not hold is unknown: no row, never counted as left
void NewRpgDoQuestAction::PassOver(NewRpgInfo::DoQuest& data, char const* reason)
{
    LOG_DEBUG("playerbots", "[New RPG] {} passes over quest target {} for quest {} ({})", bot->GetName(),
              data.targetGuid.ToString(), data.questId, reason);
    Trace(bot, "pass_over", reason, data.engagedMs / 1000.0f, data.questId,
          {{"entry", static_cast<float>(data.targetGuid.GetEntry())}});
    Planner::QuestExec::Remember(data.passed, data.passedNext, data.targetGuid);
    // Awareness AS13 (AS.38): an order's pass-over of the moment after a flight is looked at again (DoOrder, Relook)
    if (data.order)
    {
        std::string_view const why(reason);
        bool const flight = Awareness::ReadAfterFlight(botAI).flight;
        bool const moment = why == "invalid" || why == "left";
        Planner::QuestExec::NotePassed(data.relook, data.relookAt, data.targetGuid, flight, moment, getMSTime());
        // ASL1: a pass-over of the moment writes where the bot stands to an open flight stretch (`relook note`)
        if (moment && botAI->awareness && botAI->awareness->stretch.open)
            Trace(bot, "relook", "note", flight ? 1.0f : 0.0f, data.questId, StretchAlternatives(botAI, flight));
    }
    ClearTarget(data);
    // questing WQ33: the walk's pass-over is a refused stand point or a stalled walk; a lone quest's third ends its
    // status, and data with it (the callers return at once)
    if (std::string_view(reason) == "walk")
        StandRefusal(data);
}

namespace
{
// The order's open need the executor works (PickNeed's quest and objective); open.size() when none is
std::size_t WorkedNeed(NewRpgInfo::DoQuest const& data)
{
    std::vector<Planner::QuestOrderOpen> const& open = data.order->open;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    for (std::size_t at = 0; at < open.size(); ++at)
        if (open[at].quest == data.questId && open[at].objective == objective)
            return at;
    return open.size();
}
}  // namespace

void NewRpgDoQuestAction::StandRefusal(NewRpgInfo::DoQuest& data)
{
    namespace Field = Planner::QuestFieldExec;
    uint32 const questId = data.questId;
    if (!data.order)
    {
        // A lone quest has one need: its third refusal gives the quest up (the status door writes the failure row)
        if (!Field::StandRefused(data.standRefusals))
            return;
        Trace(bot, "need_closed", Field::NO_STAND, static_cast<float>(data.standRefusals), questId);
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = Field::NO_STAND});
        return;
    }
    // On an order the need closes and the order goes on with its other needs (QuestFieldExec::Takes leaves the closed
    // one); its quest's failure row is written once (an order's end writes none for it)
    std::vector<Planner::QuestOrderOpen>& open = data.order->open;
    std::size_t const need = WorkedNeed(data);
    if (need >= open.size() || Field::StandClosed(open[need].refusals))
        return;
    bool const report = Field::RefuseNeed(open, need);
    if (!Field::StandClosed(open[need].refusals))
        return;
    Trace(bot, "need_closed", Field::NO_STAND, static_cast<float>(open[need].refusals), questId,
          {{"objective", static_cast<float>(open[need].objective)}, {"left", static_cast<float>(open[need].left)}});
    if (report && !open[need].help)  // groups-guilds WS13b: a help need's quest is in no log, so none is given up
        QuestGiveUp::Noted(botAI, data, Field::NO_STAND);
}

bool NewRpgDoQuestAction::WorkTrigger(NewRpgInfo::DoQuest& data, bool const look)
{
    Planner::QuestOrderRun& run = *data.order;
    if (!run.arrivedAt)
        return false;
    // Between looks only the trigger in work goes on (one need's check); a look picks anew
    std::size_t const worked =
        data.work == static_cast<uint8>(Planner::QuestExec::Work::Explore) ? WorkedNeed(data) : run.open.size();
    if (!look && worked >= run.open.size())
        return false;
    std::vector<Planner::QuestFieldExec::TriggerSpot> const spots =
        TriggerSpots(bot, run, look ? run.open.size() : worked);
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    std::optional<std::size_t> const at =
        Planner::QuestFieldExec::PickTrigger(spots, run, Planner::QuestFieldExec::ViewOf(nodes.get()).reachYards,
                                             worked, bot->GetPositionX(), bot->GetPositionY());
    if (!at)
        return false;
    Planner::QuestFieldExec::TriggerSpot const& spot = spots[*at];
    if (spot.need != worked)
    {
        if (!PickNeed(data, spot.need))
            return false;
        // A message sent at another trigger, or another work's act, is not this trigger's hold
        data.actedAt = 0;
    }
    AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(spot.trigger);
    if (!trigger)
        return false;
    // The walk is work found: the dry clock waits while the need stays open and not closed (CloseNeed)
    run.lastFound = Planner::QuestFieldExec::Stamp(getMSTime());
    return EngageTrigger(data, WorldPosition(trigger->map, trigger->x, trigger->y, trigger->z));
}

void NewRpgDoQuestAction::CloseTrigger(NewRpgInfo::DoQuest& data)
{
    std::vector<Planner::QuestOrderOpen>& open = data.order->open;
    std::size_t const need = WorkedNeed(data);
    Planner::QuestFieldExec::CloseNeed(open, need);
    if (need < open.size())
        Trace(bot, "need_closed", "trigger", static_cast<float>(open[need].refusals), data.questId,
              {{"objective", static_cast<float>(open[need].objective)}});
    data.actedAt = 0;
    ResetWalk(data);
}

void NewRpgDoQuestAction::StandWorked(NewRpgInfo::DoQuest& data)
{
    if (!data.order)
    {
        Planner::QuestFieldExec::StandWorked(data.standRefusals);
        return;
    }
    std::size_t const need = WorkedNeed(data);
    if (need < data.order->open.size())
        Planner::QuestFieldExec::StandWorked(data.order->open[need].refusals);
}

void NewRpgDoQuestAction::LeavePlace(NewRpgInfo::DoQuest& data)
{
    ClearTarget(data);
    data.lastReachPOI = 0;
    data.pos = WorldPosition();
    data.objectiveIdx = 0;
}

bool NewRpgInternal::EndQuestAtStart(PlayerbotAI* botAI, Player* bot)
{
    auto const* data = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!data || bot->GetQuestStatus(data->questId) != QUEST_STATUS_INCOMPLETE)
        return false;
    Planner::QuestExec::Step step;
    QuestDestination place{WorldPosition(), 0, 0.0f};
    if (!NextQuestStep(botAI, bot, *data, step, place))
        return false;  // the index is still building: the first tick decides
    char const* const word = Planner::QuestExec::EndWord(step);
    if (!word)
        return false;
    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = word});
    return true;
}

std::vector<uint32> NewRpgInternal::GivenUpQuests(Player* bot)
{
    std::vector<uint32> quests = Planner::QuestLog::Read(QuestFailRecord::RowsOf(bot->GetGUID().GetCounter())).givenUp;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !botAI->planner.goals)
        return quests;
    // Planner PT5 and planner-3 PV6: the quests held for an ender that is away or a target that is dead, until its
    // respawn time
    uint64 const nowMs = GameTime::GetGameTime().count() * 1000ULL;
    std::vector<uint32> const away =
        Planner::QuestAway::Held(botAI->planner.goals->away, nowMs,
                                 [bot](uint32 quest) { return bot->FindQuestSlot(quest) < MAX_QUEST_LOG_SIZE; });
    std::vector<uint32> const spawn = Planner::QuestAside::Held(
        botAI->planner.goals->aside, nowMs, [bot](uint32 quest) { return QuestProgress(bot, quest); });
    std::vector<uint32> held;
    std::set_union(away.begin(), away.end(), spawn.begin(), spawn.end(), std::back_inserter(held));
    if (held.empty())
        return quests;
    std::vector<uint32> merged;
    std::set_union(quests.begin(), quests.end(), held.begin(), held.end(), std::back_inserter(merged));
    return merged;
}
