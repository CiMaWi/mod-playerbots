/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankReport.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "Chat.h"
#include "Guild.h"
#include "GuildBankFacts.h"
#include "GuildMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ThreadCheck.h"

using namespace GuildBankRules;
using GuildBankFacts::Member;

bool HandleGuildBankCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankCommand");
    std::string const name = args ? args : "";
    Guild* guild = name.empty() ? nullptr : sGuildMgr->GetGuildByName(name);
    if (!guild)
    {
        handler->SendErrorMessage("Usage: playerbots guild bank <guild name>");
        return false;
    }

    // Read only, on the world thread between the map updates, as `bank status`. A bot with a person for a master and
    // one that keeps no possessions take no part
    std::vector<Member> members;
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
    {
        PlayerbotAI* botAI = player && player->IsInWorld() && player->GetGuildId() == guild->GetId()
                                 ? GET_PLAYERBOT_AI(player)
                                 : nullptr;
        if (botAI && botAI->KeepsPossessions() && !botAI->HasGameClientMaster())
            members.push_back(GuildBankFacts::MemberOf(botAI));
    }
    std::sort(members.begin(), members.end(),
              [](Member const& a, Member const& b) { return a.bot->GetGUID() < b.bot->GetGUID(); });
    std::vector<GuildBankFacts::Mate> mates;
    for (Member const& member : members)
        mates.push_back(GuildBankFacts::MateOf(member.bot));

    std::vector<Owner> owners;
    std::set<uint32> offered;  // entries some member could put in
    for (Member const& member : members)
    {
        Owner owner;
        owner.guid = member.bot->GetGUID().GetCounter();
        owner.level = member.bot->GetLevel();
        owner.rank = GuildBankFacts::RankOf(member.bot);
        owner.name = member.bot->GetName();
        owner.items = GuildBankFacts::ItemsOf(member, mates);
        for (OwnedItem const& owned : owner.items)
            for (BagStack const& stack : owned.item.stacks)
                if (stack.vendor && !stack.refused && owned.item.kind != Kind::Other)
                    offered.insert(owned.entry);
        owners.push_back(std::move(owner));
    }
    for (std::size_t i = 0; i < owners.size(); ++i)
        for (uint32 const entry : offered)
        {
            Want const want = GuildBankFacts::WantOf(members[i], sObjectMgr->GetItemTemplate(entry));
            if (want.wanted || want.upgrade)
                owners[i].wants.push_back(want);
        }

    handler->PSendSysMessage("GUILDBANK {}: {} members, {} entries on offer", guild->GetName(), owners.size(),
                             offered.size());
    std::set<uint32> named;
    for (Owner const& owner : owners)
    {
        handler->PSendSysMessage("{}", RecordMember(owner));
        for (OwnedItem const& owned : owner.items)
        {
            handler->PSendSysMessage("{}", RecordItem(owner.guid, owned));
            named.insert(owned.entry);
        }
        for (Want const& want : owner.wants)
            handler->PSendSysMessage("{}", RecordWant(owner.guid, want));
    }
    for (uint32 const entry : named)
        handler->PSendSysMessage("GBNAME {} {}", entry, sObjectMgr->GetItemTemplate(entry)->Name1);
    for (Move const& move : PlanGuild(owners))
        handler->PSendSysMessage("GUILDBANK {}", DescribeMove(move));
    return true;
}
