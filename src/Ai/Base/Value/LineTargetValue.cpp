/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LineTargetValue.h"
#include "Playerbots.h"
#include "ReachRule.h"

Unit* LineTargetValue::Calculate()
{
    Player* master = GetMaster();
    if (!master)
        return nullptr;

    // A leader beyond the reach reads as absent: the follower takes the far rule (map chunks MC27)
    if (!ReachRule::InReach(bot, master))
        return nullptr;

    if (!bot->GetGroup())
        return nullptr;

    Player* prev = master;
    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player->IsAlive() || player == master)
            continue;

        if (player == bot)
            return prev;

        prev = player;
    }

    return master;
}
