/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AwarenessRetreat.h"

#include "AiObjectContext.h"
#include "Awareness.h"
#include "LastMovementValue.h"
#include "MovementActions.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "TestConstraints.h"

namespace
{
// The engine's walk (AW.47): MoveTo is a MovementAction member
class FleeWalkAction : public MovementAction
{
public:
    explicit FleeWalkAction(PlayerbotAI* botAI) : MovementAction(botAI, "retreat walk") {}

    // The last move's memory would refuse the same point for seconds, so a walk that stopped short (a root, a stun)
    // could not be ordered again
    bool Walk(uint32 mapId, float x, float y, float z)
    {
        LastMovement& last = *context->GetValue<LastMovement&>("last movement");
        last.clear();
        return MoveTo(mapId, x, y, z, false, false, false, false, MovementPriority::MOVEMENT_FORCED);
    }
};
}  // namespace

bool Awareness::FleeWalk(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, float z)
{
    return FleeWalkAction(botAI).Walk(mapId, x, y, z);
}

void AwarenessRetreatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("fight lost", {NextAction("retreat", ACTION_EMERGENCY + 2.0f)}));
}

void AwarenessRetreatStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new AwarenessRetreatMultiplier(botAI));
}

bool Awareness::LeaveWaits(PlayerbotAI* botAI)
{
    AwarenessRules::FightAnswer const* answer = Awareness::FightJudgement(botAI);
    return answer && answer->verdict == AwarenessRules::FightVerdict::Leave && !Awareness::Fleeing(botAI) &&
           TestConstraints::Retreats(botAI->testConstraints) && !botAI->HasGameClientMaster() &&
           botAI->GetBot()->IsAlive();
}

bool FightLostTrigger::IsActive() { return Awareness::LeaveWaits(botAI); }

bool AwarenessRetreatAction::Execute([[maybe_unused]] Event event) { return Awareness::TakeFlight(botAI); }

float AwarenessRetreatMultiplier::GetValue([[maybe_unused]] Action* action)
{
    return Awareness::Fleeing(botAI) ? 0.0f : 1.0f;
}
