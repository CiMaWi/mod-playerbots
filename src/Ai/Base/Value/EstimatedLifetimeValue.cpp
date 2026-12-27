/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EstimatedLifetimeValue.h"

#include <limits>

#include "AiFactory.h"
#include "ExpectedDamageRules.h"
#include "LifeRules.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SharedDefines.h"

LifeReading ReadLife(PlayerbotAI* botAI)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    LifeReading reading;
    EstimatedGroupDpsValue* const group =
        dynamic_cast<EstimatedGroupDpsValue*>(context->GetValue<float>("estimated group dps"));
    if (!group)
        return reading;
    reading.groupDps = group->Get();
    reading.othersDps = reading.groupDps - group->OwnDps();
    reading.attackers = context->GetValue<uint8>("attacker count")->Get();
    return reading;
}

float EstimatedLifeSeconds(LifeReading const& reading, Unit* target, bool othersOnly)
{
    return LifeRules::Seconds(static_cast<float>(target->GetHealth()),
                              othersOnly ? reading.othersDps : reading.groupDps,
                              target->IsCharmedOwnedByPlayerOrPlayer(), reading.othersDps > 0.0f, reading.attackers);
}

float EstimatedLifeSeconds(PlayerbotAI* botAI, Unit* target, bool othersOnly)
{
    return EstimatedLifeSeconds(ReadLife(botAI), target, othersOnly);
}

float EstimatedLifetimeValue::Calculate()
{
    Unit* target = AI_VALUE(Unit*, qualifier);
    if (!target || !target->IsAlive())
    {
        return 0.0f;
    }
    return EstimatedLifeSeconds(botAI, target);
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
    bool const alone = groupPlayer.size() == 1;
    for (Player* player : groupPlayer)
    {
        float const roleMultiplier =
            ExpectedDamage::RoleShare(alone, PlayerbotAI::IsTank(player), PlayerbotAI::IsHeal(player));
        float const basicDps = ExpectedDamage::PerSecond(static_cast<float>(player->GetLevel()));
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
