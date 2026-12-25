/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestExecRules.h"
#include "QuestFieldExec.h"
#include "QuestIndex.h"
#include "QuestLogWalk.h"
#include "RpgNavMeshSnap.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// WT35f: an exploring objective. The bot walks to its area trigger's centre, and once inside the trigger the client's
// message goes once through the session's handler (as a portal leg's does, NewRpgRoute.cpp), which credits an
// incomplete quest the trigger belongs to. The log's exploration flag says whether it counted. Ported/adapted from
// mod-playerbots PR #2632 (head d4e5d110): its explore branch, without its direct credit call and its timers
namespace
{
constexpr uint32 QUEST_TRIGGER_HOLD_MS = 2 * IN_MILLISECONDS;  // after the message: the handler's credit
// Over a trigger's centre under the water the mesh ends at the surface; within this of that point a swimming bot
// dives the rest on the engine's own straight move (the mesh has no polygon under water)
constexpr float QUEST_TRIGGER_DIVE_YARDS = 3.0f;

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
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
        bool const scripted = objective.act.how == Planner::ActHow::Trigger;
        if (Planner::QuestExec::WorkOf(objective, team) != Planner::QuestExec::Work::Explore ||
            !Planner::LogSlotOpen(bot, quest, status->second, scripted ? objective.poiIndex : Planner::POI_NONE))
            continue;
        if (scripted)
        {
            for (Planner::AreaPoint const& area : objective.areas)
                if (AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(area.trigger))
                    spots.push_back({static_cast<uint32>(need), area.trigger, trigger->map, trigger->x, trigger->y});
            continue;
        }
        if (AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(objective.target))
            spots.push_back({static_cast<uint32>(need), objective.target, trigger->map, trigger->x, trigger->y});
    }
    return spots;
}
}  // namespace

// Planner-4 PW3: any quest of the log whose open explore objective's trigger holds the bot gets the client's message
// once, whatever order the bot is on. The quest EngageTrigger works keeps its own Send/Hold/Tried accounting. A script
// that swallows the message leaves the flag unset: one try per trigger and hold, not one per tick. One walk
// of the log, no search
void NewRpgDoQuestAction::CreditTriggersHere(NewRpgInfo::DoQuest& data)
{
    if (bot->IsInCombat())
        return;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    bool const working = data.work == static_cast<uint8>(Planner::QuestExec::Work::Explore);
    QuestStatusMap const& statuses = bot->getQuestStatusMap();
    ForEachLogQuest(
        bot,
        [&](uint16 /*slot*/, uint32 questId)
        {
            auto const progress = statuses.find(questId);
            if ((progress != statuses.end() && progress->second.Explored) || (working && questId == data.questId))
                return;
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            if (!quest || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT))
                return;
            Planner::QuestRecord const* record = index->Find(questId);
            if (!record)
                return;
            for (std::uint32_t i = 0; i < Planner::QuestExec::ObjectiveCount(*record); ++i)
            {
                Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, i);
                // A script's trigger (QuestActRules.h) is entered as its own work, at its place
                if (objective.act.how != Planner::ActHow::None ||
                    Planner::QuestExec::WorkOf(objective, team) != Planner::QuestExec::Work::Explore)
                    continue;
                AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(objective.target);
                if (!trigger || !Planner::QuestExec::CreditsTrigger(false, bot->GetMapId() == trigger->map,
                                                                    bot->IsInAreaTriggerRadius(trigger), false))
                    continue;
                if (data.creditTrigger == objective.target && data.creditAt &&
                    GetMSTimeDiffToNow(data.creditAt) < QUEST_TRIGGER_HOLD_MS)
                    continue;
                data.creditTrigger = objective.target;
                data.creditAt = getMSTime();
                WorldPacket packet(CMSG_AREATRIGGER, 4);
                packet << objective.target;
                bot->GetSession()->HandleAreaTriggerOpcode(packet);
                Trace(bot, "explore_used", "trigger", bot->GetExactDist(trigger->x, trigger->y, trigger->z), questId,
                      {{"trigger", static_cast<float>(objective.target)}});
                break;
            }
        });
}

bool NewRpgDoQuestAction::EngageTrigger(NewRpgInfo::DoQuest& data, WorldPosition const& centre)
{
    using Planner::QuestExec::ExploreAct;
    // A fight first; the combat actions fight
    if (bot->IsInCombat())
        return false;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    uint32 const triggerId = record && objective < Planner::QuestExec::ObjectiveCount(*record)
                                 ? Planner::QuestExec::TriggerAt(Planner::QuestExec::ObjectiveAt(*record, objective),
                                                                 centre.GetPositionX(), centre.GetPositionY())
                                 : 0;
    AreaTrigger const* trigger = triggerId ? sObjectMgr->GetAreaTrigger(triggerId) : nullptr;

    float const yards = bot->GetDistance(centre);
    if (PutOn(data, yards))
        return true;
    ExploreAct const act = trigger ? Planner::QuestExec::ExploreVerdict(
                                         bot->IsInAreaTriggerRadius(trigger), data.actedAt != 0,
                                         data.actedAt && GetMSTimeDiffToNow(data.actedAt) >= QUEST_TRIGGER_HOLD_MS)
                                   : ExploreAct::Tried;
    switch (act)
    {
        case ExploreAct::Walk:
        {
            // The centre set on the mesh point nearest to it within the trigger's size across and twice that up and
            // down (QuestExecRules.h TriggerReach): the mesh answers a centre far from every polygon as unreachable.
            // q870's trigger 216 lies under a lake: the water polygon above it is the nearest, then the dive. No
            // tile loaded or no polygon near: the centre itself, as before
            float const size =
                Planner::QuestExec::TriggerSize(trigger->radius, trigger->length, trigger->width, trigger->height);
            WorldPosition aim = centre;
            float gap = 0.0f;
            if (bot->GetMapId() == centre.GetMapId())
            {
                float x = centre.GetPositionX();
                float y = centre.GetPositionY();
                float z = centre.GetPositionZ();
                if (NavMeshSnap::Nearest(bot->GetMap(), x, y, z, size, 2.0f * size) == NavMeshSnap::Result::Found)
                {
                    aim = WorldPosition(centre.GetMapId(), x, y, z);
                    gap = centre.GetExactDist(x, y, z);
                }
            }
            float const reach = Planner::QuestExec::TriggerReach(size, gap);
            if (gap > 0.0f && bot->isSwimming() &&
                bot->GetExactDist2d(aim.GetPositionX(), aim.GetPositionY()) <= QUEST_TRIGGER_DIVE_YARDS)
            {
                MoveTo(centre.GetMapId(), centre.GetPositionX(), centre.GetPositionY(), centre.GetPositionZ(), false,
                       false, false, true);
                return true;
            }
            if (aim != data.walkDest)
                LOG_DEBUG("playerbots",
                          "[New RPG] {} walks to area trigger {} for quest {}: size {:.1f} yd, aim ({:.1f}, {:.1f}, "
                          "{:.1f}) {:.1f} yd from its centre, reach {:.1f} yd",
                          bot->GetName(), triggerId, data.questId, size, aim.GetPositionX(), aim.GetPositionY(),
                          aim.GetPositionZ(), gap, reach);
            return WalkOn(data, aim, yards, false, data.place, reach);
        }
        case ExploreAct::Hold:
            return true;
        case ExploreAct::Tried:
            // Inside and sent, the flag still unset: a script took the message, or the trigger was out of reach
            Trace(bot, "place_tried", "trigger", yards, data.questId,
                  {{"place", static_cast<float>(data.place)}, {"trigger", static_cast<float>(triggerId)}});
            // On an order its need closes and the order goes on, its aim kept (questing-3 QT32)
            if (data.order)
            {
                CloseWorked(data, "trigger", false);
                return true;
            }
            data.tried.push_back(data.place);
            LeavePlace(data);
            return true;
        default:
            break;
    }

    ResetWalk(data);
    WorldPacket packet(CMSG_AREATRIGGER, 4);
    packet << triggerId;
    bot->GetSession()->HandleAreaTriggerOpcode(packet);
    data.actedAt = getMSTime();
    LOG_DEBUG("playerbots", "[New RPG] {} enters area trigger {} for quest {}", bot->GetName(), triggerId,
              data.questId);
    Trace(bot, "explore_used", "trigger", yards, data.questId, {{"trigger", static_cast<float>(triggerId)}});
    return true;
}

void NewRpgInternal::NoteExploreNeeds(Player* bot, Planner::QuestOrderRun const& run, float yards)
{
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    float const reach = Planner::QuestFieldExec::ViewOf(nodes.get()).reachYards;
    for (Planner::QuestFieldExec::TriggerSpot const& spot : TriggerSpots(bot, run, run.open.size()))
        if (Planner::QuestFieldExec::WorksTrigger(spot, run.open, run.order, reach))
            Trace(bot, "explore_need", "order", yards, run.open[spot.need].quest,
                  {{"trigger", static_cast<float>(spot.trigger)}, {"node", static_cast<float>(run.order.node)}});
}

bool NewRpgDoQuestAction::WorkTrigger(NewRpgInfo::DoQuest& data, bool const look)
{
    Planner::QuestOrderRun& run = *data.order;
    if (!run.arrivedAt)
        return false;
    // Between looks only the trigger in work goes on (one need's check); a look picks anew
    std::size_t const worked = data.work == static_cast<uint8>(Planner::QuestExec::Work::Explore)
                                   ? NewRpgInternal::WorkedNeed(data)
                                   : run.open.size();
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
