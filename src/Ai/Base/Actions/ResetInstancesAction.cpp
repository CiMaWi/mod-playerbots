/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ResetInstancesAction.h"
#include "PlayerbotAI.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"

bool ResetInstancesAction::Execute(Event /*event*/)
{
    // The reset unbinds the whole group's instances: the world thread handles it (map chunks MC34b)
    return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<BotPacketOperation>(bot->GetGUID(), WorldPacket(CMSG_RESET_INSTANCES, 0)));
}

bool ResetInstancesAction::isUseful() { return botAI->GetGroupLeader() == bot; };
