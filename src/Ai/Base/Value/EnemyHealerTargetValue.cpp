/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyHealerTargetValue.h"

#include "CastWatch.h"
#include "GroupClaimsBot.h"
#include "Playerbots.h"

Unit* InterruptPickValue::Calculate()
{
    return GroupClaims::PickCast(botAI, botAI->GetAiObjectContext()->GetValue<uint32>("spell id", qualifier)->Get());
}

// CF.125 (4): the tool's one pick when it is another unit than the bot's target. Before it the unit whose cast is gone
// and whose press still goes out
Unit* EnemyHealerTargetValue::Calculate()
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    if (Unit* const late = CastWatch::LatePress(botAI, qualifier); late && late != target)
        return late;

    Unit* const pick = context->GetValue<Unit*>("interrupt pick", qualifier)->Get();
    return pick != target ? pick : nullptr;
}
