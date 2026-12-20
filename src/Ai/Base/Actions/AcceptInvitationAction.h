/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ACCEPTINVITATIONACTION_H
#define PLAYERBOTS_ACCEPTINVITATIONACTION_H

#include "Action.h"
#include "UseMeetingStoneAction.h"

class PlayerbotAI;

class AcceptInvitationAction : public SummonAction
{
public:
    // summon false: the bot joins where it stands (a conversation's join, which never teleports)
    AcceptInvitationAction(PlayerbotAI* botAI, bool summon = true)
        : SummonAction(botAI, "accept invitation"), summon(summon)
    {
    }

    bool Execute(Event event) override;
    // The accept itself and what follows the join; on the world thread (GroupAcceptOperation): it changes the group
    bool Accept();

private:
    bool const summon;
};

#endif
