/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CarrierTurnValue.h"

#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "PvpTriggers.h"
#include "ValueContext.h"
#include "WarsongRules.h"

UntypedValue* ValueContext::carrier_turns(PlayerbotAI* botAI) { return new CarrierTurnValue(botAI); }

bool CarrierTurnValue::Calculate()
{
    bool const before = _turns;
    _turns = false;
    if (!PlayerHasFlag::Carries(bot) || PlayerbotAI::IsHeal(bot))
        return false;

    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (!task || !task->Turns)
        return false;

    BgSide::Chase chase;
    chase.OwnHealth = bot->GetHealthPct();
    chase.HomeYards = bot->GetExactDist2d(task->At.X, task->At.Y);
    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest enemy players"))
    {
        Player const* const enemy = ObjectAccessor::GetPlayer(*bot, guid);
        if (!enemy || !enemy->IsAlive() || !bot->IsWithinDist(enemy, BgSide::CHASE_YARDS))
            continue;

        ++chase.Enemies;
        chase.EnemyHealth = enemy->GetHealthPct();
        chase.IsHit = enemy->GetVictim() == bot || enemy->GetTarget() == bot->GetGUID();
    }

    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest friendly players"))
    {
        Player const* const mate = ObjectAccessor::GetPlayer(*bot, guid);
        chase.Mates += mate && mate != bot && mate->IsAlive() && bot->IsWithinDist(mate, BgSide::CHASE_YARDS);
    }

    _turns = BgSide::Turns(chase, before);
    return _turns;
}
