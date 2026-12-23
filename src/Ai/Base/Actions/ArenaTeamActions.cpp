/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaTeamActions.h"
#include "ArenaRecruitConfig.h"
#include "ArenaTeamMgr.h"
#include "LoadoutGrantRules.h"
#include "PlayerbotOperations.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"

bool ArenaTeamAcceptAction::Execute(Event event)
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

    ArenaTeam* at = sArenaTeamMgr->GetArenaTeamById(bot->GetArenaTeamIdInvited());
    if (!at)
        return false;

    // Scouting: a real player's invite goes through the hidden rule on the world thread (it reads the acquaintance
    // map and joins the team); the invite stays pending until then
    if (sPlayerbotAIConfig.ArenaRecruitOptions.Enable && IsRealPlayer(inviter) && sRandomPlayerbotMgr.IsRandomBot(bot))
    {
        if (PlayerbotWorldThreadProcessor::instance().QueueOperation(
                std::make_unique<ArenaTeamRecruitOperation>(bot->GetGUID(), inviter->GetGUID())))
            return true;

        // Queue full: the pending invite would never be answered, so decline it quietly through the bot's session
        // queue, which the world thread drains
        bot->GetSession()->QueuePacket(new WorldPacket(CMSG_ARENA_TEAM_DECLINE));
        return false;
    }

    bool accept = true;

    // A random bot is in one arena team, whatever its size
    bool inTeam = bot->GetArenaTeamId(at->GetSlot()) != 0;
    if (sRandomPlayerbotMgr.IsRandomBot(bot))
        for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
            inTeam = inTeam || bot->GetArenaTeamId(slot) != 0;

    if (inTeam)
    {
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "arena_team_already_in_team", "Sorry, I am already in such team", {});
        bot->Say(text, LANG_UNIVERSAL);
        accept = false;
    }

    if (accept)
    {
        // Joining changes the team's member list: the world thread handles it (map chunks MC34b)
        PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
            std::make_unique<BotPacketOperation>(bot->GetGUID(), WorldPacket(CMSG_ARENA_TEAM_ACCEPT)));
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "arena_team_thanks_for_invite", "Thanks for the invite!", {});
        bot->Say(text, LANG_UNIVERSAL);
        LOG_INFO("playerbots", "Bot {} <{}> accepts Arena Team invite", bot->GetGUID().ToString().c_str(),
                 bot->GetName().c_str());
        return true;
    }
    else
    {
        PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
            std::make_unique<BotPacketOperation>(bot->GetGUID(), WorldPacket(CMSG_ARENA_TEAM_DECLINE)));
        LOG_INFO("playerbots", "Bot {} <{}> declines Arena Team invite", bot->GetGUID().ToString().c_str(),
                 bot->GetName().c_str());
        return false;
    }

    return false;
}
