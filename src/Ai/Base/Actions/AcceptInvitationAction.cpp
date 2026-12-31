/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AcceptInvitationAction.h"

#include <algorithm>

#include "BotEvents.h"
#include "DungeonAsk.h"
#include "Event.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GoalInterface.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "ObjectAccessor.h"
#include "PersonInvites.h"
#include "PlannerBotState.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotSecurity.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "QuestLogWalk.h"
#include "RandomPlayerbotMgr.h"
#include "StarterMgr.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
// Groups-2 GR20: CompanyRules::PersonInviteOpen on the bot's own facts
bool PersonInviteOpen(Player* bot, Player* inviter)
{
    bool const sameGuild = bot->GetGuildId() && bot->GetGuildId() == inviter->GetGuildId();
    return CompanyRules::PersonInviteOpen(sPlayerbotAIConfig.GroupInvitationPermission, bot->InBattlegroundQueue(),
                                          sameGuild);
}

// The group rules of WorldSession::HandleGroupInviteOpcode, which answers an invitee in a group before it asks them
bool CanInviteNow(Player* inviter)
{
    Group* group = inviter->GetGroup();
    if (group && group->isBFGroup())
        return false;
    if (group && group->isBGGroup())
        group = inviter->GetOriginalGroup();
    if (!group)
        group = inviter->GetGroupInvite();
    if (!group)
        return true;
    bool const mayInvite = group->IsLeader(inviter->GetGUID()) || group->IsAssistant(inviter->GetGUID());
    return mayInvite && !group->IsFull();
}
}  // namespace

bool AcceptInvitationAction::Execute(Event event)
{
    // Groups-2 GR18: the core's packet to an invitee already in a group carries the flag 0 and the inviter's name
    // (WorldSession::HandleGroupInviteOpcode); a random bot notes a person's such invite for its plan
    WorldPacket packet = event.getPacket();
    if (packet.GetOpcode() == SMSG_GROUP_INVITE && packet.size() > 1)
    {
        packet.rpos(0);
        uint8 invited = 1;
        packet >> invited;
        if (!invited)
        {
            std::string name;
            packet >> name;
            return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
                std::make_unique<GroupAcceptOperation>(bot->GetGUID(), summon, false, name));
        }
    }
    // From a map thread the bot is a member a world update later; the invite itself may still be queued (LfgAction)
    return PlayerbotWorldThreadProcessor::instance().RunNowOrQueue(
        std::make_unique<GroupAcceptOperation>(bot->GetGUID(), summon, answered));
}

// The person's facts the bot's map thread may not read, here on the world thread: its level, its group's seats and
// bots, the quests open in its log, how well the bot knows it
void AcceptInvitationAction::NotePersonInvite(Player* inviter, bool grouped)
{
    PersonInvites::Note note;
    note.inviter = inviter->GetGUID();
    note.personLevel = static_cast<uint8>(inviter->GetLevel());
    note.grouped = grouped;
    note.atMs = std::max<uint32>(getMSTime(), 1);
    note.score = FriendMgr::Knows(bot->GetGUID().GetCounter(), inviter->GetGUID().GetCounter());
    Group* group = inviter->GetGroup();
    if (!group)
        note.party.push_back(DungeonAsk::SeatOf(inviter));
    else
    {
        note.botSeats = CompanyRules::BotSeats(GroupPurposeMgr::RosterOf(group));
        // map-chunks-2 MD13: a member out of the bot's reach by its class only
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource())
                note.party.push_back(DungeonAsk::SeatSeenBy(member, bot));
    }
    ForEachLogQuest(inviter,
                    [&](uint16 /*slot*/, uint32 quest)
                    {
                        if (inviter->GetQuestStatus(quest) == QUEST_STATUS_INCOMPLETE)
                            note.quests.push_back(quest);
                    });
    PersonInvites::Instance().Put(bot->GetGUID().GetCounter(), std::move(note));
    botAI->planner.AskPlan(Planner::ASK_OTHER, Planner::Asker::Invite);
    // LI27c: no event brings the look that submits the job: one at the next update, and one once the jobs' spacing
    // is over
    botAI->Notify(BotEvents::Packet);
    botAI->LookAgainIn(Planner::GoalApply::MIN_SNAPSHOT_MS);
}

bool AcceptInvitationAction::NoteGroupedInvite(std::string const& inviterName)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AcceptInvitationAction::NoteGroupedInvite");
    Player* inviter = ObjectAccessor::FindPlayerByName(inviterName);
    Group* group = bot->GetGroup();
    if (!inviter || !group || group->IsMember(inviter->GetGUID()) || !sRandomPlayerbotMgr.IsRandomBot(bot) ||
        !IsPersonPlayer(inviter) || botAI->IsOpposing(inviter) || bot->InBattleground() || group->isRaidGroup() ||
        !PersonInviteOpen(bot, inviter) || !CanInviteNow(inviter))
        return false;
    // A group of bots only: a person's company or another person's group holds the bot
    if (CompanyRules::Holds(GroupPurposeMgr::RosterOf(group), CompanyRules::Who::Person))
        return false;
    NotePersonInvite(inviter, true);
    return true;
}

bool AcceptInvitationAction::AnswerPerson(PlayerbotAI* botAI, ObjectGuid inviterGuid, bool take, bool grouped,
                                          std::string_view reply)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AcceptInvitationAction::AnswerPerson");
    Player* bot = botAI->GetBot();
    Player* inviter = ObjectAccessor::FindPlayer(inviterGuid);
    if (!inviter)
        return false;

    bool joined = false;
    if (take && grouped)
    {
        // WS.77: the take owns the leave; the row while it is still a member, then the person's invite again
        if (Group* group = bot->GetGroup(); group && !group->IsMember(inviterGuid) && CanInviteNow(inviter))
        {
            EventLog::Emit(bot, EventLog::EventType::GroupLeave, "offer", group->GetGUID().GetCounter());
            group->RemoveMember(bot->GetGUID());
        }
        if (!bot->GetGroup() && inviter->GetSession())
        {
            WorldPacket packet(CMSG_GROUP_INVITE, bot->GetName().size() + 1 + 4);
            packet << bot->GetName();
            packet << uint32(0);
            inviter->GetSession()->HandleGroupInviteOpcode(packet);
        }
    }
    if (take && bot->GetGroupInvite())
    {
        AcceptInvitationAction accept(botAI, false, true);
        joined = accept.Accept();
    }
    else if (!take && !grouped && bot->GetGroupInvite())
    {
        WorldPacket data(SMSG_GROUP_DECLINE, 10);
        data << bot->GetName();
        inviter->SendDirectMessage(&data);
        bot->UninviteFromGroup();
    }
    if (CompanyRules::AnswerSaid(take, joined))
        StarterMgr::Instance().OnAnswer(bot, inviter, reply);
    return joined;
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

    // Groups-2 GR18 (GR.10): a random bot prices a person's invitation by its plan; the level, gain and busy terms
    // are the planner's (CompanyRules::Price), so LevelFor does not judge it. The other faction is declined at once,
    // and GR20 (U3 review): so is any while the server's own gates are shut (CompanyRules::PersonInviteOpen:
    // invitations off, a battleground queue), for the plan's answer and the conversation's yes alike
    bool const personAsks = sRandomPlayerbotMgr.IsRandomBot(bot) && IsPersonPlayer(inviter);
    bool const personDeclined = personAsks && (botAI->IsOpposing(inviter) || !PersonInviteOpen(bot, inviter));
    if (personAsks && !answered && !personDeclined)
    {
        NotePersonInvite(inviter, false);
        return false;
    }

    if (personDeclined ||
        (!personAsks && !botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, false, inviter)))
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

    // The conversation's yes is the invitation's answer: no held note is left to be declined `busy` at its bound
    if (answered)
        PersonInvites::Instance().Take(bot->GetGUID().GetCounter());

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
