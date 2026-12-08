/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOT_NEWRPGDOJOIN_H
#define PLAYERBOT_NEWRPGDOJOIN_H

#include "NewRpgBaseAction.h"

// An assembly offer the bot took (groups and guilds WS12c, plan section 3.6): the take went to the world thread with
// the Join goal's start (Planner's StartGoal), which seats takers at the step's end and adds them to the asker's group.
// The status waits for that and ends by itself: passed over (the offer gone without a membership), the purpose ended,
// the group left, or its deadline (PastDeadline: the step's end and a grace, once joined the purpose's deadline). The
// way to the meeting place and the wait there are WS12d's
class NewRpgDoJoinAction : public NewRpgBaseAction
{
public:
    NewRpgDoJoinAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg do join") {}
    bool Execute(Event event) override;

    // The status core's deadline of the wait (NewRpgStatus.cpp)
    static bool PastDeadline(PlayerbotAI* botAI);
    // The time the world thread has after the step's end to seat the takers and join them
    static constexpr uint32 JOIN_GRACE_SECONDS = 30;
};

#endif
