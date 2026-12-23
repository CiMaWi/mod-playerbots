/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Beset.h"

#include "BesetRules.h"
#include "Live.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SurvivalPick.h"

bool BesetValue::Calculate()
{
    if (!Live::FightsPlayers(bot))
        return beset = false;

    uint32 const nowMs = getMSTime();
    BesetRules::Facts facts;
    facts.enemies = Survival::PlayersOn(bot);
    if (facts.enemies)
        aimedAtMs = nowMs;
    facts.quietMs = getMSTimeDiff(aimedAtMs, nowMs);
    if (!beset && facts.enemies)
    {
        facts.physicalShare = Survival::PhysicalShare(botAI, bot);
        facts.health = bot->GetHealthPct();
        facts.liveS = Live::Of(botAI, bot).liveS;
    }
    return beset = BesetRules::Holds(beset, facts);
}

bool BesetTrigger::IsActive() { return AI_VALUE(bool, "beset") == wanted; }

bool HealsAtRiskTrigger::IsActive()
{
    if (!Live::FightsPlayers(bot))
        return false;

    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member && member->IsAlive() && member->GetHealthPct() < HEALTH && Survival::PlayersOn(member) &&
            bot->IsWithinDistInMap(member, YARDS) && Live::Of(botAI, member).liveS < LIVE_S)
            return true;
    return false;
}
