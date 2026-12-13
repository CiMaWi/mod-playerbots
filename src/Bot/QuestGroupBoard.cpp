/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestGroupBoard.h"

#include <string_view>

#include "Chat.h"
#include "EventLog.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "ThreadCheck.h"

namespace
{
using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;

// Why the bot cannot be a member of a new questing group with the first one, else empty
std::string_view Refusal(Player* bot, Player* first, GroupPurposeMgr const& purposes)
{
    if (!bot || !GET_PLAYERBOT_AI(bot) || IsSelfBot(bot) || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return "not an online random bot";
    if (bot->GetGroup())
        return "in a group";
    if (bot->InBattleground() || bot->InArena())
        return "in a battleground";
    if (purposes.ByAsker(bot->GetGUID().GetCounter()))
        return "has a live purpose";
    if (bot->GetMapId() != first->GetMapId())
        return "on another map";
    return {};
}
}  // namespace

std::string QuestGroupBoard::Form(std::vector<Player*> const& bots)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Form");
    if (bots.size() < MIN_MEMBERS || bots.size() > MAX_MEMBERS)
        return "a questing group has 2 to 4 members";

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    for (size_t i = 0; i < bots.size(); ++i)
    {
        Player* const bot = bots[i];
        std::string_view const wrong = Refusal(bot, bots[0], purposes);
        if (!wrong.empty())
            return (bot ? bot->GetName() : std::string("?")) + " is " + std::string(wrong);
        for (size_t j = 0; j < i; ++j)
            if (bots[j] == bot)
                return bot->GetName() + " is named twice";
    }

    // No master, no summon, no invitation (as assembly joins): the first holds the leader flag
    Group* group = new Group;
    if (!group->Create(bots[0]))
    {
        delete group;
        return "the group could not be made";
    }
    sGroupMgr->AddGroup(group);
    for (size_t i = 1; i < bots.size(); ++i)
    {
        if (group->AddMember(bots[i]))
            continue;
        // It has no purpose yet: its disband ends nothing
        group->Disband(true);
        return bots[i]->GetName() + " was refused by the group";
    }

    // WS.27: loot free for all, so a member's tagged kill and its loot are open to every member (set after Create,
    // which stores group loot: a restart's group comes back with that)
    group->SetLootMethod(FREE_FOR_ALL);
    group->SendUpdate();

    GroupPurposeRules::SetOrder order;
    order.kind = Kind::Questing;
    order.map = bots[0]->GetMapId();
    order.x = bots[0]->GetPositionX();
    order.y = bots[0]->GetPositionY();
    order.z = bots[0]->GetPositionZ();
    order.seconds = 0;
    std::string const refused = purposes.Set(bots[0], order);
    if (!refused.empty())
    {
        group->Disband(true);
        return refused;
    }

    uint32 const id = group->GetGUID().GetCounter();
    std::string names;
    for (Player* bot : bots)
    {
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "formed", id, static_cast<int64>(bots.size()));
        names += (names.empty() ? "" : ",") + bot->GetName();
    }
    LOG_INFO("playerbots", "Quest group: {} formed ({})", id, names);
    return "";
}

bool QuestGroupBoard::HandleFormCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleFormCommand");
    std::vector<Player*> bots;
    for (std::string_view const word : GroupPurposeRules::Words(args ? args : ""))
    {
        std::string const name(word);
        Player* bot = ObjectAccessor::FindPlayerByName(name);
        if (!bot)
        {
            handler->SendErrorMessage("QGROUP form: refused, {} is not online", name);
            return false;
        }
        bots.push_back(bot);
    }

    std::string const refused = Instance().Form(bots);
    if (!refused.empty())
    {
        handler->SendErrorMessage("QGROUP form: refused, {}", refused);
        return false;
    }

    Group const* group = bots[0]->GetGroup();
    handler->PSendSysMessage("QGROUP form: group {} formed, {} members", group ? group->GetGUID().GetCounter() : 0,
                             bots.size());
    return true;
}

bool QuestGroupBoard::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleListCommand");
    uint32 count = 0;
    for (Purpose const* purpose : GroupPurposeMgr::Instance().All())
    {
        if (purpose->kind != Kind::Questing)
            continue;

        ++count;
        std::string members;
        if (Group const* group = sGroupMgr->GetGroupByGUID(purpose->group))
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
                members += (members.empty() ? "" : ",") + slot.name;
        handler->PSendSysMessage("QGROUP {}: state {} members {}", purpose->group,
                                 GroupPurposeRules::StateWord(purpose->state), members.empty() ? "-" : members);
    }
    handler->PSendSysMessage("QGROUP list: {} groups", count);
    return true;
}
