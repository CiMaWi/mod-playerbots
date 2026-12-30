/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupMembers.h"

#include <utility>

#include "EventLog.h"
#include "GroupMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ThreadCheck.h"

namespace
{
// The queued leave's refusals: a self bot, and a battleground, where the bot's group is the battleground's raid
bool MayLeave(Player* bot) { return !IsSelfBot(bot) && !bot->InBattleground(); }
}  // namespace

Group* GroupMembers::Make(Player* leader)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupMembers::Make");
    Group* group = new Group;
    if (!group->Create(leader))
    {
        delete group;
        return nullptr;
    }
    sGroupMgr->AddGroup(group);
    return group;
}

bool GroupMembers::Add(Group* group, Player* member, uint8 roles)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupMembers::Add");
    return group->AddMember(member, roles);
}

void GroupMembers::WriteLeave(ObjectGuid member, uint32 groupId, char const* cause)
{
    if (Player* online = ObjectAccessor::FindConnectedPlayer(member))
        EventLog::Emit(online, EventLog::EventType::GroupLeave, cause, groupId);
    else
        EventLog::EmitAt(member.GetCounter(), WorldLogFormat::Place{}, EventLog::EventType::GroupLeave, cause, groupId);
}

void GroupMembers::Remove(Group* group, ObjectGuid member, RemoveMethod method)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupMembers::Remove");
    group->RemoveMember(member, method);
}

void GroupMembers::Leave(Player* bot, char const* cause, RemoveMethod method)
{
    Group* group = bot->GetGroup();
    if (!group || !MayLeave(bot))
        return;

    if (!PlayerbotThreadCheck::IsWorldThread())
    {
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            botAI->LeaveOrDisbandGroup(cause);
        return;
    }

    WriteLeave(bot->GetGUID(), group->GetGUID().GetCounter(), cause);
    Remove(group, bot->GetGUID(), method);
}

void GroupMembers::LeaveAll(uint32 groupId, std::vector<ObjectGuid> const& members, char const* cause)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupMembers::LeaveAll");
    std::vector<std::pair<ObjectGuid, RemoveMethod>> leaving;
    for (ObjectGuid const& guid : members)
    {
        Player* const online = ObjectAccessor::FindConnectedPlayer(guid);
        if (online && !MayLeave(online))
            continue;
        WriteLeave(guid, groupId, cause);
        leaving.emplace_back(guid, online ? GROUP_REMOVEMETHOD_LEAVE : GROUP_REMOVEMETHOD_DEFAULT);
    }

    for (auto const& [guid, method] : leaving)
    {
        // Got again each time: a removal may have disbanded the group
        Group* group = sGroupMgr->GetGroupByGUID(groupId);
        if (group && group->IsMember(guid))
            Remove(group, guid, method);
    }
}
