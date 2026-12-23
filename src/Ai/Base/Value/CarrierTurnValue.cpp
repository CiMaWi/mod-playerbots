/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CarrierTurnValue.h"

#include "Group.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "PvpTriggers.h"
#include "Timer.h"
#include "ValueContext.h"
#include "WarsongRules.h"

namespace
{
bool IsAfterBot(Player const* bot, Player const* enemy)
{
    return enemy->GetVictim() == bot || enemy->GetTarget() == bot->GetGUID();
}
}  // namespace

UntypedValue* ValueContext::carrier_turns(PlayerbotAI* botAI) { return new CarrierTurnValue(botAI); }

CarrierStay CarrierTurnValue::Calculate()
{
    if (!PlayerHasFlag::Carries(bot))
    {
        _turns = false;
        _waitedMs = 0;
        _waitsSinceMs = 0;
        return CarrierStay::GoesOn;
    }

    if (Turns())
    {
        // A fight is no waiting
        _waitsSinceMs = 0;
        return CarrierStay::Turns;
    }

    return Waits() ? CarrierStay::Waits : CarrierStay::GoesOn;
}

bool CarrierTurnValue::Turns()
{
    bool const before = _turns;
    _turns = false;
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (!task || !task->Turns || PlayerbotAI::IsHeal(bot))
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
        chase.IsHit = IsAfterBot(bot, enemy);
    }

    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest friendly players"))
    {
        Player const* const mate = ObjectAccessor::GetPlayer(*bot, guid);
        chase.Mates += mate && mate != bot && mate->IsAlive() && bot->IsWithinDist(mate, BgSide::CHASE_YARDS);
    }

    _turns = BgSide::Turns(chase, before);
    return _turns;
}

bool CarrierTurnValue::Waits()
{
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (!task || !task->WaitsFor)
        return false;

    uint32 const nowMs = getMSTime();
    if (_waitsSinceMs)
        _waitedMs += getMSTimeDiff(_waitsSinceMs, nowMs);

    BgSide::Company company;
    company.HomeYards = bot->GetExactDist2d(task->At.X, task->At.Y);
    company.WaitedMs = _waitedMs;
    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest enemy players"))
    {
        Player const* const enemy = ObjectAccessor::GetPlayer(*bot, guid);
        company.Hunters += enemy && enemy->IsAlive() && IsAfterBot(bot, enemy);
    }

    if (Group const* const group = bot->GetGroup())
    {
        for (GroupReference const* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player const* const mate = itr->GetSource();
            if (!mate || mate == bot || !mate->IsAlive() || !mate->IsInMap(bot))
                continue;

            float const yards = bot->GetExactDist2d(mate);
            company.With += yards <= BgSide::COMPANY_YARDS;
            company.Behind += yards > BgSide::COMPANY_YARDS && yards <= BgSide::BEHIND_YARDS;
        }
    }

    bool const waits = BgSide::WaitsForCompany(company, task->WaitsFor * IN_MILLISECONDS);
    _waitsSinceMs = waits ? nowMs : 0;
    return waits;
}
