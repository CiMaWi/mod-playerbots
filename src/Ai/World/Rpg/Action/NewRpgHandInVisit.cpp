/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <variant>

#include "BankMailState.h"
#include "Creature.h"
#include "ErrandTasks.h"
#include "GameObject.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Visit.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

// The errand stop's hand-in visit (the visit kind `hand_in`, Visit.h): the ender of completed quests, a creature or a
// game object. One talk hands in all it takes and accepts the fitting quests it offers (WT.6)
namespace BankMail
{
namespace
{
ObjectGuid FindEnder(Player* bot, VisitState const& visit)
{
    float const yards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS;
    WorldObject const* found = nullptr;
    if (visit.gameObject)
        found = bot->FindNearestGameObject(visit.entry, yards);
    else
        found = bot->FindNearestCreature(visit.entry, yards);
    return found ? found->GetGUID() : ObjectGuid();
}

WorldObject const* ResolveEnder(Player* bot, ObjectGuid object)
{
    WorldObject const* ender = ObjectAccessor::GetWorldObject(*bot, object);
    Creature const* creature = ender ? ender->ToCreature() : nullptr;
    return creature && !creature->IsAlive() ? nullptr : ender;
}

bool EnderInReach(Player* bot, WorldObject const& ender, float& /*range*/)
{
    return bot->CanInteractWithQuestGiver(ObjectAccessor::GetWorldObject(*bot, ender.GetGUID()));
}

VisitTurn HandInToEnder(PlayerbotAI* botAI, Player* bot)
{
    if (!botAI->rpgInfo.RunningErrandTask())
        return {VisitNext::End, VisitEnd::Reset};
    NewRpgErrandsAction(botAI).TalkToEnder(botAI->bankMail.visit.object);
    // The talk may have ended the errand: its status is asked anew
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || errands->stop >= errands->stops.size())
        return {VisitNext::End, VisitEnd::Reset};
    errands->visited = true;
    WorldTravel::SettleTalk(errands->stops[errands->stop].tasks,
                            [bot](uint32 quest) { return bot->GetQuestStatus(quest) == QUEST_STATUS_COMPLETE; });
    return {VisitNext::End, VisitEnd::Done};
}

bool WriteHandInEnd(PlayerbotAI* botAI, Player* bot, VisitState const& visit, VisitEnd end)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "hand_in", VisitEndWord(VisitKind::HandIn, end), 0.0f,
                       {}, visit.entry);
    // Only a talk counts as something done there (the act noted it)
    NewRpgInternal::EndStopVisit(botAI, end, false);
    return false;
}

constexpr VisitKindRow HAND_IN_VISIT{
    .startWord = "hand_in",
    .searchYards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS,
    .missing = VisitEnd::NoSpot,
    .limitSeconds = &ErrandVisitSeconds,
    .find = &FindEnder,
    .resolve = &ResolveEnder,
    .reach = &EnderInReach,
    .approach = nullptr,
    .awaited = nullptr,
    .act = &HandInToEnder,
    .end = &WriteHandInEnd};
}  // namespace

VisitKindRow const& HandInVisitRow() { return HAND_IN_VISIT; }
}  // namespace BankMail
