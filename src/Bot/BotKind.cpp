/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotKind.h"

#include <atomic>

#include "ArenaOnlyConfig.h"
#include "Battleground.h"
#include "BotKindRules.h"
#include "CompanyRules.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "LadderConfig.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Population.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"

namespace
{
// Written on the world thread at config load, read on every map thread: relaxed, as nothing else is published with it
std::atomic<bool> s_livingWorld{false};
std::atomic<bool> s_followsTargets{false};
}  // namespace

bool BotKind::LivingWorld() { return s_livingWorld.load(std::memory_order_relaxed); }

bool BotKind::FollowsTargets() { return s_followsTargets.load(std::memory_order_relaxed); }

void BotKind::LoadLivingWorld()
{
    // Population::LoadConfig and PlayerbotAIConfig::Initialize both call this, in either order, and on ".reload config"
    // only the first of them runs again
    bool const living = BotKindRules::LivingWorld(sPlayerbotAIConfig.Ladder.Role == LADDER_ROLE_ARENA,
                                                  sPlayerbotAIConfig.ArenaOnly.Enable);
    s_livingWorld.store(living, std::memory_order_relaxed);

    // The config table's value, so ".reload config" switches it (Population::LoadConfig runs again after the walk)
    bool const followKey = Population::Options().FollowTargets;
    s_followsTargets.store(BotKindRules::FollowsTargets(living, followKey), std::memory_order_relaxed);
}

bool BotKind::IsPersistentBot(Player* bot)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    return botAI && botAI->IsPersistentBot();
}

bool BotKind::KeepsPossessions(Player* bot)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    return botAI && botAI->KeepsPossessions();
}

bool BotKind::StandsWithPerson(PlayerbotAI* botAI)
{
    std::optional<GroupPurposeRules::Kind> kind;
    bool withPerson = false;
    if (auto const purpose = GroupPurposeMgr::Instance().PurposeOf(botAI->GetBot()))
    {
        kind = purpose->kind;
        withPerson = purpose->withPerson;
    }
    return CompanyRules::StandsWithPerson(botAI->HasGameClientMaster(), kind, withPerson);
}

bool BotKind::NoClientPlays(Player const* player)
{
    WorldSession const* session = player ? player->GetSession() : nullptr;
    if (!session)
        return false;
    bool const randomBotAccount = sPlayerbotAIConfig.IsInRandomAccountList(session->GetAccountId());
    return BotKindRules::NoClientPlays(LivingWorld(), randomBotAccount, session->IsHeadless());
}

// B changes within a session only when the bot's master becomes the bot itself (IsRandomBot's selfbot term), and the
// manager's set gains a bot before its login and loses it with its logout: refreshed after the AI is attached
// (PlayerbotsMgr::AddPlayerbotData) and in SetMaster
void PlayerbotAI::RefreshKind()
{
    randomBot.store(bot && sRandomPlayerbotMgr.IsRandomBot(bot), std::memory_order_relaxed);
}

bool PlayerbotAI::IsPersistentBot() const
{
    return BotKindRules::IsPersistentBot(BotKind::LivingWorld(), randomBot.load(std::memory_order_relaxed));
}

// A persistent bot keeps what it owns (upkeep, bank, mail, planner) whoever leads its group: a random bot takes no
// master (groups-2 GR.6), so no person takes its possessions and plans out of its hands
bool PlayerbotAI::KeepsPossessions() { return IsPersistentBot(); }

// A random bot obeys no chat command, not even an unsecured one: only a GM's test commands and its own (`.playerbots
// exec` from the console) pass (groups-2 GR.6, CompanyRules::CommandLevel). Silent: the bot is no one's servant to
// answer. The invitation level is a different question and stays PlayerbotSecurity::LevelFor's (the accept asks it).
bool BotKind::RefusesCommand(Player* bot, Player* from)
{
    if (!bot || !from || from == bot)
        return false;

    std::optional<CompanyRules::Level> const level =
        CompanyRules::CommandLevel(GroupPurposeMgr::WhoIs(bot), from->CanBeGameMaster());
    return level && *level < CompanyRules::Level::Invite;
}

bool BotKind::LeaderAsksLeave(Player* bot, Player* from, uint32_t type, std::string_view text)
{
    if (type != CHAT_MSG_WHISPER || !bot || !from || !bot->GetGuildId() || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return false;

    std::string_view const prefix = sPlayerbotAIConfig.CommandPrefix;
    if (!text.starts_with(prefix) || text.substr(prefix.size()) != "guild leave")
        return false;

    Guild const* guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    return guild && guild->GetLeaderGUID() == from->GetGUID();
}

// Who a bot in a group follows as its master (moved here from PlayerbotAI.cpp with groups-2's random-bot rule, GRL1)
Player* PlayerbotAI::FindNewMaster()
{
    // Ideally we want to have the leader as master.
    Group* group = bot->GetGroup();
    // Only allow real players as masters unless in battleground.
    if (!group)
        return nullptr;

    Player* groupLeader = ReachRule::GroupLeaderAnyReach(this);
    // Outside a battleground the user's group rules pick (groups-2 GR12a, CompanyRules::MasterFor): none for a random
    // bot, else the leader or the first other person or self bot among the members in the world and the bot's raid
    if (!bot->InBattleground())
    {
        if (!groupLeader)
            return nullptr;
        CompanyRules::Roster roster{{groupLeader->GetGUID().GetCounter(), GroupPurposeMgr::WhoIs(groupLeader), true}};
        std::vector<Player*> players{groupLeader};
        for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
        {
            Player* member = gref->GetSource();
            if (!member || member == bot || member == groupLeader || !member->IsInWorld() ||
                !member->IsInSameRaidWith(bot))
                continue;
            roster.push_back({member->GetGUID().GetCounter(), GroupPurposeMgr::WhoIs(member), false});
            players.push_back(member);
        }
        uint32 const master = CompanyRules::MasterFor(GroupPurposeMgr::WhoIs(bot), bot->GetGUID().GetCounter(), roster);
        for (size_t i = 0; master && i < roster.size(); ++i)
            if (roster[i].guid == master)
                return players[i];
        return nullptr;
    }

    PlayerbotAI* leaderBotAI = GET_PLAYERBOT_AI(groupLeader);
    if (!leaderBotAI || IsSelfBot(groupLeader))
        return groupLeader;

    // Find the real player in group
    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* member = gref->GetSource();
        if (!member || member == bot || !member->IsInWorld() || !member->IsInSameRaidWith(bot))
            continue;

        PlayerbotAI* memberBotAI = GET_PLAYERBOT_AI(member);
        if ((!memberBotAI || IsSelfBot(member)) && !bot->InBattleground())
            return member;

        if (bot->InBattleground() && bot->GetBattleground() &&
            bot->GetBattleground()->GetBgTypeID(true) == BATTLEGROUND_AV && !GET_PLAYERBOT_AI(member) &&
            member->InBattleground() && bot->GetMapId() == member->GetMapId())
        {
            // Skip if same BG but same subgroup or lower level
            if (!group->SameSubGroup(bot, member) || member->GetLevel() < bot->GetLevel())
                continue;

            // Follow real player only if higher honor points
            uint32 honorpts = member->GetHonorPoints();
            if (bot->GetHonorPoints() && honorpts < bot->GetHonorPoints())
                continue;

            return member;
        }
    }
    return nullptr;
}
