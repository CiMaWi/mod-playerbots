/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildPersons.h"

#include <algorithm>
#include <utility>

#include "CharacterCache.h"
#include "GameTime.h"
#include "Guild.h"
#include "GuildBook.h"
#include "GuildMgr.h"
#include "ObjectAccessor.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "SharedDefines.h"

namespace
{
Planner::SharedSlot<Guilds::GuildIds> personGuildsSlot;

ObjectGuid PlayerGuid(uint32 guid) { return ObjectGuid::Create<HighGuid::Player>(guid); }

bool HasRandomBot(Guild const& guild)
{
    auto const& members = guild.GetUnorderedMembers();
    return std::any_of(members.begin(), members.end(),
                       [](auto const& member) { return Guilds::OnBotAccount(PlayerGuid(member.first)); });
}
}  // namespace

bool Guilds::OnBotAccount(ObjectGuid guid)
{
    return sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(guid));
}

bool Guilds::LedByPerson(Guild const& guild)
{
    return !sPlayerbotAIConfig.RandomBotAccounts.empty() && !OnBotAccount(guild.GetLeaderGUID());
}

Guilds::MemberChanges Guilds::SyncMembers(BotMembers& members, Guild const& guild, uint32 now)
{
    MemberChanges changes;
    auto const& inCore = guild.GetUnorderedMembers();
    for (auto const& [guid, member] : members)
        if (!inCore.contains(guid))
            changes.gone.push_back(guid);
    for (uint32 const guid : changes.gone)
        members.erase(guid);

    for (auto const& [guid, member] : inCore)
    {
        if (members.contains(guid) || !OnBotAccount(PlayerGuid(guid)))
            continue;

        if (Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid)))
        {
            int32 const played = static_cast<int32>(bot->GetTotalPlayedTime());
            members[guid] = {now, played, played};
            changes.added.push_back(guid);
        }
    }
    return changes;
}

void Guilds::LearnRecipes(BotMembers& members, uint32 now)
{
    BotMember* oldest = nullptr;
    Player* online = nullptr;
    for (auto& [guid, member] : members)
        if (!oldest || member.recipesAt < oldest->recipesAt)
            if (Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(guid)))
            {
                oldest = &member;
                online = bot;
            }
    if (!oldest || oldest->recipesAt == now)
        return;

    oldest->recipes = Planner::KnownRecipes(online);
    oldest->herbalism = online->GetSkillValue(SKILL_HERBALISM);
    oldest->mining = online->GetSkillValue(SKILL_MINING);
    oldest->recipesAt = now;
}

std::shared_ptr<Guilds::GuildIds const> Guilds::PersonGuilds()
{
    static std::shared_ptr<GuildIds const> const empty = std::make_shared<GuildIds const>();
    std::shared_ptr<GuildIds const> guilds = personGuildsSlot.Current();
    return guilds ? guilds : empty;
}

bool Guilds::MembersHelp(Player const* bot)
{
    uint32 const guild = bot->GetGuildId();
    return guild && (View()->contains(guild) || PersonGuilds()->contains(guild));
}

GuildPersons::Entry* GuildPersons::Find(uint32 id)
{
    if (auto const found = _guilds.find(id); found != _guilds.end())
        return &found->second;

    Guild const* guild = sGuildMgr->GetGuildById(id);
    if (!guild || !Guilds::LedByPerson(*guild) || !HasRandomBot(*guild))
        return nullptr;

    Entry& entry = _guilds[id];
    Guilds::SyncMembers(entry.members, *guild, static_cast<uint32>(GameTime::GetGameTime().count()));
    _viewStale = true;
    return &entry;
}

void GuildPersons::Add(uint32 id, Guilds::BotMembers members, Guilds::Recruiting recruiting)
{
    Entry& entry = _guilds[id];
    entry.members = std::move(members);
    entry.recruiting = std::move(recruiting);
    _viewStale = true;
}

GuildPersons::Entry GuildPersons::Release(uint32 id)
{
    auto const found = _guilds.find(id);
    if (found == _guilds.end())
        return {};

    Entry entry = std::move(found->second);
    _guilds.erase(found);
    _viewStale = true;
    return entry;
}

GuildPersons::Looked GuildPersons::Look(uint32 now)
{
    if (_guilds.empty())
        return {};

    auto next = _guilds.upper_bound(_cursor);
    if (next == _guilds.end())
        next = _guilds.begin();
    _cursor = next->first;

    Guild const* guild = sGuildMgr->GetGuildById(next->first);
    if (!guild || !HasRandomBot(*guild))
    {
        _guilds.erase(next);
        _viewStale = true;
        return {};
    }
    if (Guilds::OnBotAccount(guild->GetLeaderGUID()))
        return {next->first, true};

    Entry& entry = next->second;
    Guilds::SyncMembers(entry.members, *guild, now);
    uint32 const elapsed = GuildRules::SinceLook(entry.lastLook, now);
    entry.lastLook = now;
    for (auto& [bot, member] : entry.members)
        member.absent =
            GuildRules::CountSpan(member.absent, elapsed, !ObjectAccessor::FindConnectedPlayer(PlayerGuid(bot)));
    Guilds::LearnRecipes(entry.members, now);
    return {next->first, false};
}

std::vector<uint32> GuildPersons::LedByBots() const
{
    std::vector<uint32> ids;
    for (auto const& [id, entry] : _guilds)
        if (Guild const* guild = sGuildMgr->GetGuildById(id); guild && Guilds::OnBotAccount(guild->GetLeaderGUID()))
            ids.push_back(id);
    return ids;
}

void GuildPersons::ForgetBot(uint32 bot)
{
    for (auto& [id, entry] : _guilds)
    {
        entry.members.erase(bot);
        entry.recruiting.ForgetBot(bot);
    }
}

void GuildPersons::PublishView(bool enabled)
{
    if (enabled == _viewEnabled && !_viewStale)
        return;

    _viewEnabled = enabled;
    _viewStale = false;
    auto ids = std::make_shared<Guilds::GuildIds>();
    if (enabled)
        for (auto const& [id, entry] : _guilds)
            ids->insert(id);
    personGuildsSlot.Publish(std::move(ids));
}
