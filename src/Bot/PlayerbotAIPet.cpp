/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The bot calls its pet back. Moved out of PlayerbotAI.cpp, which is at its size ceiling (CS16)
#include "AiObjectContext.h"
#include "CharmInfo.h"
#include "MotionMaster.h"
#include "Pet.h"
#include "PetRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Value.h"

void PlayerbotAI::PetFollow()
{
    Pet* pet = bot->GetPet();
    if (!pet)
        return;
    aiObjectContext->GetValue<PetRules::SentOrder>("pet attack order")->Reset();
    pet->AttackStop();
    pet->CastStop();
    pet->ClearInPetCombat();
    pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
    if (pet->ToPet())
        pet->ToPet()->ClearCastWhenWillAvailable();
    CharmInfo* charmInfo = pet->GetCharmInfo();
    if (!charmInfo)
        return;
    charmInfo->SetCommandState(COMMAND_FOLLOW);

    charmInfo->SetIsCommandAttack(false);
    charmInfo->SetIsAtStay(false);
    charmInfo->SetIsReturning(true);
    charmInfo->SetIsCommandFollow(true);
    charmInfo->SetIsFollowing(false);
    charmInfo->RemoveStayPosition();
    charmInfo->SetForcedSpell(0);
    charmInfo->SetForcedTargetGUID();
}

// The pet stops its attack and forgets the order it was given, so the next order is sent again
void PlayerbotAI::StopPetAttack()
{
    Pet* pet = bot->GetPet();
    if (!pet)
        return;
    aiObjectContext->GetValue<PetRules::SentOrder>("pet attack order")->Reset();
    pet->AttackStop();
}
