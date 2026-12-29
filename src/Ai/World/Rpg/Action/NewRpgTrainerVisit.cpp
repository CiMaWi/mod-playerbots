/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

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

// The errand stop's trainer visit (the visit kind `trainer`, Visit.h): a class, riding, weapon or profession trainer
// at the stop or up to STOP_JOIN_YARDS from it (a vendor stop that passes it)
namespace BankMail
{
namespace
{
ObjectGuid FindTrainer(Player* bot, VisitState const& visit)
{
    Creature const* found =
        bot->FindNearestCreature(visit.entry, WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS);
    return found ? found->GetGUID() : ObjectGuid();
}

WorldObject const* ResolveTrainer(Player* bot, ObjectGuid object)
{
    Creature const* trainer = ObjectAccessor::GetCreature(*bot, object);
    return trainer && trainer->IsAlive() ? trainer : nullptr;
}

bool TrainerInReach(Player* bot, WorldObject const& trainer, float& /*range*/)
{
    return bot->IsWithinDistInMap(&trainer, INTERACTION_DISTANCE);
}

VisitTurn LearnFromTrainer(PlayerbotAI* botAI, Player* bot)
{
    WorldTravel::ErrandTask const* const task = botAI->rpgInfo.RunningErrandTask();
    if (!task)
        return {VisitNext::End, VisitEnd::Reset};
    Creature* trainer = ObjectAccessor::GetCreature(*bot, botAI->bankMail.visit.object);
    if (!trainer)
        return {VisitNext::End, VisitEnd::NoSpot};

    if (task->Kind == WorldTravel::ErrandKind::Ride)
        NewRpgInternal::RideAtTrainer(botAI, trainer);
    else if (task->Kind == WorldTravel::ErrandKind::Weapon)
        NewRpgInternal::LearnAtWeaponMaster(botAI, trainer);
    else if (task->Kind == WorldTravel::ErrandKind::Profession)
        NewRpgInternal::LearnAtProfessionTrainer(botAI, trainer);
    else
        NewRpgInternal::TrainAtTrainer(botAI, trainer);
    return {VisitNext::End, VisitEnd::Done};
}

bool WriteTrainerEnd(PlayerbotAI* botAI, Player* bot, VisitState const& visit, VisitEnd end)
{
    if (end == VisitEnd::NoSpot || end == VisitEnd::Unreached)
    {
        Creature const* trainer = ObjectAccessor::GetCreature(*bot, visit.object);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "no_trainer",
                           trainer && trainer->IsAlive() ? bot->GetExactDist(trainer) : -1.0f, {},
                           visit.entry);  // yards; -1 none in reach
    }
    else
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "trainer", VisitEndWord(VisitKind::Trainer, end),
                           0.0f, {}, visit.entry);
    // A trip that reached its trainer's stop did something there, found or not: not an errand_abort
    NewRpgInternal::EndStopVisit(botAI, end, WorldTravel::StateAfterVisit(end) != WorldTravel::TaskState::ToDo);
    return false;
}

constexpr VisitKindRow TRAINER_VISIT{
    .startWord = "trainer",
    .searchYards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS,
    .missing = VisitEnd::NoSpot,
    .limitSeconds = &ErrandVisitSeconds,
    .find = &FindTrainer,
    .resolve = &ResolveTrainer,
    .reach = &TrainerInReach,
    .approach = nullptr,
    .awaited = nullptr,
    .act = &LearnFromTrainer,
    .end = &WriteTrainerEnd};
}  // namespace

VisitKindRow const& TrainerVisitRow() { return TRAINER_VISIT; }
}  // namespace BankMail
