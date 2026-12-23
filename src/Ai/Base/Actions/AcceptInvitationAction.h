/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ACCEPTINVITATIONACTION_H
#define PLAYERBOTS_ACCEPTINVITATIONACTION_H

#include <string>

#include "Action.h"
#include "ObjectGuid.h"
#include "UseMeetingStoneAction.h"

class PlayerbotAI;

class AcceptInvitationAction : public SummonAction
{
public:
    // summon false: the bot joins where it stands (a conversation's join, which never teleports). answered: the
    // invitation's answer is given (a random bot's planner took a person's invitation, or the bridge's join_group)
    AcceptInvitationAction(PlayerbotAI* botAI, bool summon = true, bool answered = false)
        : SummonAction(botAI, "accept invitation"), summon(summon), answered(answered)
    {
    }

    bool Execute(Event event) override;
    // The accept itself and what follows the join; on the world thread (GroupAcceptOperation): it changes the group.
    // Groups-2 GR18: a random bot invited by a person is not accepted here unless answered: the invitation waits for
    // the bot's plan (PersonInvites)
    bool Accept();
    // Groups-2 GR18, the world thread: the core refused a person's invite because the bot is in a group (its
    // SMSG_GROUP_INVITE without the invited flag): a random bot in a group of bots holds it for its plan as well
    bool NoteGroupedInvite(std::string const& inviterName);
    // Groups-2 GR18, the world thread: the planner's answer to the person's invitation (PersonInviteAnswerOperation).
    // A take accepts it; a grouped bot leaves its group of bots first (GroupLeave offer) and the person's invite is
    // made again. A decline declines a pending invite. Either is said to the person (StarterMgr::OnAnswer, whisper;
    // reply: the reply word of the `decision company invite` row, the starter's detail)
    static bool AnswerPerson(PlayerbotAI* botAI, ObjectGuid inviter, bool take, bool grouped,
                             std::string_view reply = {});

private:
    // A person's invitation of this random bot, held for its plan (PersonInvites), which is asked at once
    void NotePersonInvite(Player* inviter, bool grouped);

    bool const summon;
    bool const answered;
};

#endif
