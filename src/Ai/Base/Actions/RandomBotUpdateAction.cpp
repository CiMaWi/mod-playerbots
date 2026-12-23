/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RandomBotUpdateAction.h"

#include "Event.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"

bool RandomBotUpdateAction::Execute(Event /*event*/)
{
    if (!sRandomPlayerbotMgr.IsRandomBot(bot))
        return false;

    Player* const groupLeader = ReachRule::GroupLeaderAnyReach(botAI);
    if (bot->GetGroup() && groupLeader)
    {
        PlayerbotAI* groupLeaderBotAI = GET_PLAYERBOT_AI(groupLeader);
        if (!groupLeaderBotAI || IsSelfBot(groupLeader))
            return true;
    }

    if (botAI->HasPlayerNearby(sPlayerbotAIConfig.GrindDistance))
        return true;

    return sRandomPlayerbotMgr.ProcessBot(bot);
}

bool RandomBotUpdateAction::isUseful() { return AI_VALUE(bool, "random bot update"); }
