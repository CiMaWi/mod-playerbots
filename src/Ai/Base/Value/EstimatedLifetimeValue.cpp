/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EstimatedLifetimeValue.h"
#include "AiFactory.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "ReachRule.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "TargetTrial.h"

namespace
{
constexpr float PLAYER_DAMAGE_SHARE = 0.25f;  // [E] of the estimate, in a fight with players
}

float EstimatedLifeSeconds(PlayerbotAI* botAI, Unit* target)
{
    float const dps = botAI->GetAiObjectContext()->GetValue<float>("estimated group dps")->Get();
    return target->GetHealth() / (target->IsCharmedOwnedByPlayerOrPlayer() ? dps * TargetTrial::LifeShare(botAI, PLAYER_DAMAGE_SHARE) : dps);
}

namespace
{
constexpr float PLAYER_DAMAGE_SHARE = 0.25f;  // [E] of the estimate, in a fight with players
}

float EstimatedLifeSeconds(PlayerbotAI* botAI, Unit* target)
{
    float const dps = botAI->GetAiObjectContext()->GetValue<float>("estimated group dps")->Get();
    return target->GetHealth() / (target->IsCharmedOwnedByPlayerOrPlayer() ? dps * PLAYER_DAMAGE_SHARE : dps);
}

float EstimatedLifetimeValue::Calculate()
{
    Unit* target = AI_VALUE(Unit*, qualifier);
    if (!target || !target->IsAlive())
    {
        return 0.0f;
    }
    float res = EstimatedLifeSeconds(botAI, target);
    bool aoePenalty = AI_VALUE(uint8, "attacker count") >= 3;
    if (aoePenalty)
        res /= 0.75f;
    // bot->Say(target->GetName() + " lifetime: " + std::to_string(res), LANG_UNIVERSAL);
    return res;
}

float EstimatedGroupDpsValue::Calculate()
{
    float totalDps = 0;
    ownDps = 0.0f;

    std::vector<Player*> groupPlayer = {bot};
    if (Group* group = bot->GetGroup())
    {
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (member == bot)  // calculated
                continue;

            // Ignore real players and SelfBots as they may not help with damage.
            if (!GET_PLAYERBOT_AI(member) || IsSelfBot(member))
                continue;

            if (!member || !member->IsInWorld() || !member->IsAlive())
                continue;

            if (member->GetMapId() != bot->GetMapId())
                continue;

            if (member->GetExactDist(bot) > sPlayerbotAIConfig.SightDistance)
                continue;

            groupPlayer.push_back(member);
        }
    }
    for (Player* player : groupPlayer)
    {
        float roleMultiplier;
        if (PlayerbotAI::IsTank(player))
            roleMultiplier = 0.3f;
        else if (PlayerbotAI::IsHeal(player))
            roleMultiplier = 0.1f;
        else
            roleMultiplier = 1.0f;
        float basicDps = GetBasicDps(player->GetLevel());
        float basicGs = GetBasicGs(player->GetLevel());
        uint32 mixedGearScore = PlayerbotAI::GetMixedGearScore(player, true, false, 12);
        float gs_modifier = (float)mixedGearScore / basicGs;
        // bonus for wotlk epic gear
        if (mixedGearScore >= 300)
        {
            gs_modifier *= 1 + (mixedGearScore - 300) * 0.01;
        }
        if (gs_modifier < 0.75)
            gs_modifier = 0.75;
        if (gs_modifier > 4)
            gs_modifier = 4;
        float const dps = basicDps * roleMultiplier * gs_modifier;
        totalDps += dps;
        if (player == bot)
            ownDps = dps;
    }
    // Group buff bonus
    float bonus = 1.0f;
    if (groupPlayer.size() >= 25)
        bonus = 1.2f;
    else if (groupPlayer.size() >= 10)
        bonus = 1.1f;
    else if (groupPlayer.size() >= 5)
        bonus = 1.05f;
    ownDps *= bonus;
    return totalDps * bonus;
}

float EstimatedGroupDpsValue::GetBasicDps(uint32 level)
{
    float basic_dps;

    if (level <= 15)
    {
        basic_dps = 5 + level * 1;
    }
    else if (level <= 25)
    {
        basic_dps = 20 + (level - 15) * 2;
    }
    else if (level <= 45)
    {
        basic_dps = 40 + (level - 25) * 3;
    }
    else if (level <= 55)
    {
        basic_dps = 100 + (level - 45) * 20;
    }
    else if (level <= 60)
    {
        basic_dps = 300 + (level - 55) * 50;
    }
    else if (level <= 70)
    {
        basic_dps = 550 + (level - 60) * 65;
    }
    else
    {
        basic_dps = 1200 + (level - 70) * 200;
    }
    return basic_dps;
}

float EstimatedGroupDpsValue::GetBasicGs(uint32 level)
{
    float basic_gs;

    if (level <= 8)
    {
        basic_gs = PlayerbotFactory::CalcMixedGearScore(level + 5, ITEM_QUALITY_NORMAL);
    }
    else if (level <= 15)
    {
        basic_gs = PlayerbotFactory::CalcMixedGearScore(level + 5, ITEM_QUALITY_UNCOMMON);
    }
    else if (level <= 60)
    {
        basic_gs = PlayerbotFactory::CalcMixedGearScore(level + 5, ITEM_QUALITY_RARE);
    }
    else if (level <= 70)
    {
        basic_gs = PlayerbotFactory::CalcMixedGearScore(85 + (level - 60) * 3, ITEM_QUALITY_RARE);
    }
    else
    {
        basic_gs = PlayerbotFactory::CalcMixedGearScore(155 + (level - 70) * 4, ITEM_QUALITY_RARE);
    }
    return basic_gs;
}
