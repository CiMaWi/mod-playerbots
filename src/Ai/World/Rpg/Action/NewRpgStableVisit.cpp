/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <variant>

#include "BankMailState.h"
#include "Creature.h"
#include "ErrandTasks.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Visit.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

// The errand stop's stable visit (the visit kind `stable_master`, Visit.h): the stable master stores the unwanted pet
namespace BankMail
{
namespace
{
ObjectGuid FindStableMaster(Player* bot, VisitState const& visit)
{
    Creature const* found =
        bot->FindNearestCreature(visit.entry, WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS);
    return found ? found->GetGUID() : ObjectGuid();
}

WorldObject const* ResolveStableMaster(Player* bot, ObjectGuid object)
{
    Creature const* master = ObjectAccessor::GetCreature(*bot, object);
    return master && master->IsAlive() ? master : nullptr;
}

bool StableMasterInReach(Player* bot, WorldObject const& master, float& /*range*/)
{
    return bot->IsWithinDistInMap(&master, INTERACTION_DISTANCE);
}

VisitTurn StoreAtStableMaster(PlayerbotAI* botAI, Player* bot)
{
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || !botAI->rpgInfo.RunningErrandTask())
        return {VisitNext::End, VisitEnd::Reset};
    Creature* master = ObjectAccessor::GetCreature(*bot, botAI->bankMail.visit.object);
    if (!master)
        return {VisitNext::End, VisitEnd::NoSpot};

    uint32 stored = 0;
    NewRpgInternal::StableStep const step =
        NewRpgInternal::StableAtMaster(botAI, master, errands->work.stableSinceMs, stored);
    if (step == NewRpgInternal::StableStep::Wait)
        return {VisitNext::Pending, VisitEnd::Done};
    if (step == NewRpgInternal::StableStep::Stored)
        errands->work.stableStored = stored;
    else if (WorldTravel::ErrandTask* const task = botAI->rpgInfo.RunningErrandTask())
        task->State = WorldTravel::TaskState::Nothing;  // the master was there and stored nothing
    return {VisitNext::End, VisitEnd::Done};
}

bool WriteStableEnd(PlayerbotAI* botAI, Player* bot, VisitState const& visit, VisitEnd end)
{
    if (end == VisitEnd::NoSpot || end == VisitEnd::Unreached)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "stable_master", 0.0f, {}, visit.entry);
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "stable_master",
                           VisitEndWord(VisitKind::Stable, end), 0.0f, {}, visit.entry);
    // As a trainer: a trip that reached the stable master's stop did something there
    NewRpgInternal::EndStopVisit(botAI, end, WorldTravel::StateAfterVisit(end) != WorldTravel::TaskState::ToDo);
    return false;
}

constexpr VisitKindRow STABLE_VISIT{
    .startWord = "stable_master",
    .searchYards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS,
    .missing = VisitEnd::NoSpot,
    .limitSeconds = &ErrandVisitSeconds,
    .find = &FindStableMaster,
    .resolve = &ResolveStableMaster,
    .reach = &StableMasterInReach,
    .approach = nullptr,
    .awaited = nullptr,
    .act = &StoreAtStableMaster,
    .end = &WriteStableEnd};
}  // namespace

VisitKindRow const& StableVisitRow() { return STABLE_VISIT; }
}  // namespace BankMail
