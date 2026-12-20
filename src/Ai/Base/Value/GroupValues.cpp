/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupValues.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ServerFacade.h"

GuidVector GroupMembersValue::Calculate()
{
    // Only the members within reach (map chunks MC24): a far one is absent
    GuidVector members;
    for (Player* member : ReachRule::MembersInReach(bot))
        members.push_back(member->GetGUID());

    return members;
}

bool IsFollowingPartyValue::Calculate()
{
    if (botAI->GetGroupLeader() == bot)
        return true;

    if (botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT))
        return true;

    return false;
};

bool IsNearLeaderValue::Calculate()
{
    Player* groupLeader = botAI->GetGroupLeader();

    if (!groupLeader)
        return false;

    if (groupLeader == bot)
        return true;

    return ServerFacade::instance().GetDistance2d(bot, botAI->GetGroupLeader()) < sPlayerbotAIConfig.SightDistance;
}

bool BoolANDValue::Calculate()
{
    std::vector<std::string> values = split(getQualifier(), ',');

    for (auto value : values)
    {
        if (!AI_VALUE(bool, value))
            return false;
    }

    return true;
}

uint32 GroupBoolCountValue::Calculate()
{
    uint32 count = 0;

    for (ObjectGuid guid : AI_VALUE(GuidVector, "group members"))
    {
        Player* player = ObjectAccessor::FindPlayer(guid);

        if (!player || !ReachRule::InReach(bot, player))
            continue;

        if (!GET_PLAYERBOT_AI(player))
            continue;

        if (PAI_VALUE2(bool, "and", getQualifier()))
            return count++;
    }

    return count;
};

bool GroupBoolANDValue::Calculate()
{
    for (ObjectGuid guid : AI_VALUE(GuidVector, "group members"))
    {
        Player* player = ObjectAccessor::FindPlayer(guid);

        if (!player || !ReachRule::InReach(bot, player))
            continue;

        if (!GET_PLAYERBOT_AI(player))
            continue;

        if (!PAI_VALUE2(bool, "and", getQualifier()))
            return false;
    }

    return true;
};

bool GroupBoolORValue::Calculate()
{
    for (ObjectGuid guid : AI_VALUE(GuidVector, "group members"))
    {
        Player* player = ObjectAccessor::FindPlayer(guid);

        if (!player || !ReachRule::InReach(bot, player))
            continue;

        if (!GET_PLAYERBOT_AI(player))
            continue;

        if (PAI_VALUE2(bool, "and", getQualifier()))
            return true;
    }

    return false;
};

bool GroupReadyValue::Calculate()
{
    bool inDungeon = !WorldPosition(bot).isOverworld();

    for (ObjectGuid guid : AI_VALUE(GuidVector, "group members"))
    {
        Player* member = ObjectAccessor::FindPlayer(guid);

        if (!member || !ReachRule::InReach(bot, member))
            continue;

        if (inDungeon)  // In dungeons all following members need to be alive before continueing.
        {
            PlayerbotAI* memberAi = GET_PLAYERBOT_AI(member);

            bool isFollowing = memberAi ? memberAi->HasStrategy("follow", BOT_STATE_NON_COMBAT) : true;

            if (!member->IsAlive() && isFollowing)
                return false;
        }

        // We only wait for members that are in range otherwise we might be waiting for bots stuck in dead loops
        // forever.
        if (botAI->GetGroupLeader() &&
            ServerFacade::instance().GetDistance2d(member, botAI->GetGroupLeader()) > sPlayerbotAIConfig.SightDistance)
            continue;

        if (member->GetHealthPct() < sPlayerbotAIConfig.AlmostFullHealth)
            return false;

        if (!member->GetPower(POWER_MANA))
            continue;

        float mana = (static_cast<float>(member->GetPower(POWER_MANA)) / member->GetMaxPower(POWER_MANA)) * 100;

        if (mana < sPlayerbotAIConfig.MediumMana)
            return false;
    }

    return true;
};
