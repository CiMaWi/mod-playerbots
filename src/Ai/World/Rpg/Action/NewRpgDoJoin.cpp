/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgDoJoin.h"

#include <memory>
#include <optional>
#include <vector>

#include "AssemblyMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "Player.h"
#include "PlayerbotAI.h"

namespace
{
uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

// The step's offer is still in the bot's inbox: its takers are not seated yet
bool StillOffered(Player* bot, NewRpgInfo::DoJoin const& data)
{
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    auto const it = inbox->byBot.find(bot->GetGUID().GetCounter());
    if (it == inbox->byBot.end())
        return false;
    for (AssemblyMgr::OfferNote const& note : it->second)
        if (note.asker == data.asker && note.serial == data.serial)
            return true;
    return false;
}
}  // namespace

bool NewRpgDoJoinAction::Execute(Event /*event*/)
{
    auto* const data = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    if (!data)
        return false;

    // The world thread seats the takers and joins them in the same pass that withdraws the step's offers, before it
    // publishes the inbox: a bot that sees its offer gone and is in no group of the asker was passed over
    Group const* const group = bot->GetGroup();
    if (group && group->IsMember(ObjectGuid::Create<HighGuid::Player>(data->asker)))
    {
        std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
        if (!purpose || purpose->asker != data->asker)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "purpose_ended"});
            return true;
        }
        if (!data->joined)
        {
            data->joined = true;
            data->deadline = purpose->deadline + JOIN_GRACE_SECONDS;
        }
        return true;  // a member waits for its purpose (WS12d: the way to the meeting place and the wait there)
    }
    if (data->joined)
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "left"});
        return true;
    }
    if (!StillOffered(bot, *data))
    {
        // The asker's choice, not the bot's failure: an end from outside the goal, not judged
        RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, {.word = "passed_over"});
        return true;
    }
    return true;  // the step has not ended yet
}

bool NewRpgDoJoinAction::PastDeadline(PlayerbotAI* botAI)
{
    auto const* const data = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    return data && Now() > data->deadline;
}
