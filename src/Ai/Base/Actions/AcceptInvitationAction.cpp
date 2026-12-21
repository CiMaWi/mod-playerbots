/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AcceptInvitationAction.h"
#include "Event.h"
#include "GroupPurposeMgr.h"
#include "ObjectAccessor.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotSecurity.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "ThreadCheck.h"
#include "WorldPacket.h"

bool AcceptInvitationAction::Execute(Event /*event*/)
{
    // From a map thread the bot is a member a world update later; the invite itself may still be queued (LfgAction)
    return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<GroupAcceptOperation>(bot->GetGUID(), summon));
}

bool AcceptInvitationAction::Accept()
{
    PLAYERBOT_CHECK_WORLD_THREAD("AcceptInvitationAction::Accept");

    Group* grp = bot->GetGroupInvite();
    if (!grp)
        return false;
    Player* inviter = ObjectAccessor::FindPlayer(grp->GetLeaderGUID());
    if (!inviter)
        return false;

    if (!botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, false, inviter))
    {
        WorldPacket data(SMSG_GROUP_DECLINE, 10);
        data << bot->GetName();
        inviter->SendDirectMessage(&data);
        bot->UninviteFromGroup();
        return false;
    }

    if (bot->isAFK() && !IsSelfBot(bot))
        bot->ToggleAFK();

    WorldPacket p;
    uint32 roles_mask = 0;
    p << roles_mask;
    bot->GetSession()->HandleGroupAcceptOpcode(p);

    if (!bot->GetGroup() || !bot->GetGroup()->IsMember(inviter->GetGUID()))
        return false;

    // A bot's invite to a group with a live purpose (groups and guilds WS1a): no master from a bot, no follow, no
    // summon; the member keeps its own engines and planner and travels by itself
    if (GET_PLAYERBOT_AI(inviter) && !IsSelfBot(inviter) && GroupPurposeMgr::Instance().ServesPurpose(bot->GetGroup()))
    {
        botAI->ResetStrategies();
        botAI->Reset();
        return true;
    }

    // A random bot takes no master from a person or a self bot and follows none (groups-2 GR12a,
    // CompanyRules::TakesMaster): it keeps its own engines and planner, the company GroupPurposeMgr sets builds it so.
    // A bot's invite outside a purpose stays upstream's
    bool const fromBot = GET_PLAYERBOT_AI(inviter) && !IsSelfBot(inviter);
    bool const kindTakesMaster = CompanyRules::TakesMaster(GroupPurposeMgr::WhoIs(bot));
    bool const takesMaster = fromBot || kindTakesMaster;
    if (fromBot && sRandomPlayerbotMgr.IsRandomBot(bot))
        botAI->SetMaster(inviter);
    botAI->ResetStrategies();
    botAI->ChangeStrategy(takesMaster ? "+follow,-lfg,-bg" : "-lfg,-bg", BOT_STATE_NON_COMBAT);
    botAI->Reset();

    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault("hello", "Hello", {}));

    // No random bot is summoned to a group (groups-2 C10): it travels by itself; account alts keep the summon
    if (summon && kindTakesMaster && sPlayerbotAIConfig.SummonWhenGroup &&
        bot->GetDistance(inviter) > sPlayerbotAIConfig.SightDistance)
    {
        Teleport(inviter, bot, true);
    }
    return true;
}
