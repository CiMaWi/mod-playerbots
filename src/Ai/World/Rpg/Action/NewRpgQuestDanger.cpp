/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// A quest order's danger (awareness): the way a creature shut and the danger a flight left. Split from
// NewRpgQuestExec.cpp (CS13's ceiling)

#include <utility>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BlockedWayTypes.h"
#include "BotTravel.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgQuestCamp.h"
#include "NewRpgStatusEnd.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "QuestFieldExec.h"
#include "Steering.h"
#include "Timer.h"
#include "TravelMgr.h"

bool NewRpgDoQuestAction::AttackFoe(NewRpgInfo::DoQuest& data, ObjectGuid foe)
{
    if (!botAI->DoSpecificAction("new rpg attack quest target", Event(), true))
        return false;
    // The combat engine orders the walk later, by the creature's name
    data.held.foe = foe;
    Steering::HearsBlocked(botAI, foe.GetRawValue());
    return true;
}

// Awareness AS13 (AS.29): a flight does not end the order; the danger awareness raised while it ran does, `danger`,
// read at every step of the order out of combat (its walk, wait and engage alike: a bot fleeing on its way to the
// target never reaches the engage while the danger lasts; ASL1). AwarenessRules::DangerEndsOrder is the rule
bool NewRpgDoQuestAction::EndsInDanger(NewRpgInfo::DoQuest& data)
{
    // Awareness-6 AY5: the walk to the order's own ender, which the giver search ordered
    bool const ender = std::exchange(enderShut, false);
    if (bot->IsInCombat())
        return false;
    Planner::QuestOrderRun& run = data.order;
    // Awareness AS18c (AS.33, AS.55, AV.41): the walk found no way round a creature: the order's own walk
    // (QuestFieldExec::OwnsGiveUp, WalkBlocked), an attack on its held target too (AV.41), or the end of the order's
    // trip, which replanned by itself first (RpgStatus::TakeTripBlocked); the order ends `danger`, awareness's
    // `way_blocked`
    std::vector<BlockedWay::Spot> shut;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    bool const walksToTarget = !data.held.targetGuid.IsEmpty() && data.walkToTarget && data.walkDest != WorldPosition();
    // The foe can be another than the target: one that stands in the way of its use
    bool const ownWalk = !ender && Planner::QuestFieldExec::OwnsGiveUp(trip, trip && trip->aside, walksToTarget) &&
                         (WalkBlocked(data.held.targetGuid, &shut) || WalkBlocked(data.held.foe, &shut));
    // Awareness-7 AZ13: a trip's creatures were noted as its legs failed
    if (ownWalk)
        NewRpgHelpers::NoteOrderShutBy(botAI, shut);
    bool const blocked = ender || ownWalk || (!trip && RpgStatus::TakeTripBlocked(botAI));
    // AS.65, AV.27: a walk to a held target or to a field spot passes it over and another is picked; the order ends
    // only at the third in one order (AwarenessRules::PassesBlocked), with no spot left, or on a walk to another
    // place of its own
    if (blocked && !ender)
    {
        if (blockedOrderAt != run.startedAt)
        {
            blockedOrderAt = run.startedAt;
            blockedPasses = 0;
        }
        botAI->GetTravel().NoteBlocked(shut);
        // a held target's every walk is to it, the one its attack ordered too
        bool const toTarget = !data.held.targetGuid.IsEmpty();
        // Questing classic QC8: what the order's end may say of these quests (Planner::OnOrderEnd)
        if (toTarget && !data.held.assist)
            Planner::QuestFieldExec::NoteShut(run, data.questId);
        WorldPosition const aim =
            run.waitSpot ? WorldPosition(run.order.mapId, run.waitX, run.waitY, run.waitZ) : data.pos;
        float const pointYards =
            Planner::QuestFieldExec::OrderYards(run.order.mapId == bot->GetMapId(), bot->GetDistance(data.pos));
        // the node's point too: the trip to it may still have run when the spot was drawn
        bool const toSpot = !toTarget && (data.walkDest == aim || data.walkDest == data.pos) &&
                            Planner::QuestFieldExec::PassesSpot(run, NewRpgInternal::GROUP_SPOT_PLACE, pointYards);
        if (AwarenessRules::PassesBlocked(toTarget || toSpot, blockedPasses))
        {
            if (toTarget)
            {
                PassOver(data, "way_blocked");
                return true;
            }
            if (NewRpgInternal::PassWaitPlace(bot, data))
            {
                ResetWalk(data);
                return true;
            }
        }
        if (!toTarget)
            for (uint32 const quest : Planner::QuestFieldExec::PlaceQuests(run.order))
                Planner::QuestFieldExec::NoteShut(run, quest);
    }
    // Planner-8 PQ14b: a flight's danger of the order's time takes the event (RaiseForOrder), and the place is
    // dangerous
    run.wayBlocked = blocked && Awareness::RaiseOrderDanger(botAI, AwarenessRules::DangerCause::WayBlocked,
                                                            run.startedAt) == AwarenessRules::DangerCause::WayBlocked;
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
    return false;
}
