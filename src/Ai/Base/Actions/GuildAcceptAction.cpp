/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildAcceptAction.h"

#include "Event.h"
#include "GuildBook.h"
#include "GuildPersons.h"
#include "PlayerbotOperations.h"
#include "PlayerbotSecurity.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"

namespace
{
// The guild book weighs the guild and gives the bot's answer
class GuildInviteAnswerOperation : public PlayerbotOperation
{
public:
    explicit GuildInviteAnswerOperation(ObjectGuid botGuid) : _botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        if (!bot)
            return false;

        GuildBook::Instance().AnswerInvite(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GuildInviteAnswer"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
};

// A person's invitation: the bot's own answer (GuildBook::AnswerPersonInvite)
class GuildPersonInviteOperation : public PlayerbotOperation
{
public:
    GuildPersonInviteOperation(ObjectGuid botGuid, ObjectGuid person) : _botGuid(botGuid), _person(person) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        if (!bot)
            return false;

        GuildBook::Instance().AnswerPersonInvite(bot, ObjectAccessor::FindPlayer(_person));
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GuildPersonInvite"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    ObjectGuid _person;
};

bool IsRandomBotAccount(Player const* player)
{
    return sPlayerbotAIConfig.IsInRandomAccountList(player->GetSession()->GetAccountId());
}
}  // namespace

bool GuildAcceptAction::Execute(Event event)
{
    WorldPacket p(event.getPacket());
    p.rpos(0);
    Player* inviter = nullptr;
    std::string Invitedname;
    p >> Invitedname;

    if (normalizePlayerName(Invitedname))
        inviter = ObjectAccessor::FindPlayerByName(Invitedname.c_str());

    if (!inviter)
        return false;

    bool accept = true;
    uint32 guildId = inviter->GetGuildId();
    // The invitation of a join that is done already: the guild book's change, the bridge's join_guild
    if (guildId && bot->GetGuildId() == guildId)
        return true;

    // Between two bots the books decide, a person's guild's too; a person's invitation is answered here, also into a
    // bots' guild
    if (guildId && IsRandomBotAccount(inviter) && IsRandomBotAccount(bot) &&
        (Guilds::View()->contains(guildId) || Guilds::PersonGuilds()->contains(guildId)))
        return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
            std::make_unique<GuildInviteAnswerOperation>(bot->GetGUID()));

    if (!guildId)
    {
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault("guild_accept_inviter_not_in_guild",
                                                                          "You are not in a guild!", {}));
        accept = false;
    }
    else if (bot->GetGuildId())
    {
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault("guild_accept_already_in_guild",
                                                                          "Sorry, I am in a guild already", {}));
        accept = false;
    }
    else if (sRandomPlayerbotMgr.IsRandomBot(bot) && IsPersonPlayer(inviter))
        return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
            std::make_unique<GuildPersonInviteOperation>(bot->GetGUID(), inviter->GetGUID()));
    else if (!botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, false, inviter, true))
    {
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "guild_accept_declined", "Sorry, I don't want to join your guild :(", {}));
        accept = false;
    }

    // Joining changes the guild's member list: the world thread handles it (map chunks MC34b)
    WorldPacket answer(accept ? CMSG_GUILD_ACCEPT : CMSG_GUILD_DECLINE);
    PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<BotPacketOperation>(bot->GetGUID(), std::move(answer)));

    return true;
}
