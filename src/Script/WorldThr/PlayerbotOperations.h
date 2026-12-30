/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTOPERATIONS_H
#define PLAYERBOTS_PLAYERBOTOPERATIONS_H

#include "AcceptInvitationAction.h"
#include "ArenaJoins.h"
#include "ArenaRecruit.h"
#include "ArenaTeamFormation.h"
#include "ArenaTeamMgr.h"
#include "BattleGroundJoinAction.h"
#include "BotArenaTeams.h"
#include "BotKind.h"
#include "Event.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GuildMgr.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "PlayerbotOperation.h"
#include "Playerbots.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "SendMailAction.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "UseMeetingStoneAction.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"

// Group invite operation
class GroupInviteOperation : public PlayerbotOperation
{
public:
    GroupInviteOperation(ObjectGuid botGuid, ObjectGuid targetGuid)
        : m_botGuid(botGuid), m_targetGuid(targetGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);

        if (!bot || !target)
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Bot or target not found");
            return false;
        }

        // Check if target is already in a group
        if (target->GetGroup())
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Target {} is already in a group", target->GetName());
            return false;
        }

        Group* group = bot->GetGroup();

        // Create group if bot doesn't have one
        if (!group)
        {
            group = new Group;
            if (!group->Create(bot))
            {
                delete group;
                LOG_ERROR("playerbots", "GroupInviteOperation: Failed to create group for bot {}", bot->GetName());
                return false;
            }
            sGroupMgr->AddGroup(group);
            LOG_DEBUG("playerbots", "GroupInviteOperation: Created new group for bot {}", bot->GetName());
        }

        // Convert to raid if needed (more than 5 members)
        if (!group->isRaidGroup() && group->GetMembersCount() >= 5)
        {
            group->ConvertToRaid();
            LOG_DEBUG("playerbots", "GroupInviteOperation: Converted group to raid");
        }

        // Add member to group
        if (group->AddMember(target))
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Successfully added {} to group", target->GetName());
            if (sPlayerbotAIConfig.SummonWhenGroup && target->GetDistance(bot) > sPlayerbotAIConfig.SightDistance)
            {
                PlayerbotAI* targetAI = sPlayerbotsMgr.GetPlayerbotAI(target);
                if (targetAI)
                {
                    SummonAction summonAction(targetAI, "group summon");
                    summonAction.Teleport(bot, target, true);
                }
            }
            return true;
        }
        else
        {
            LOG_ERROR("playerbots", "GroupInviteOperation: Failed to add {} to group", target->GetName());
            return false;
        }
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }  // High priority (player-facing)

    std::string GetName() const override { return "GroupInvite"; }

    bool IsValid() const override
    {
        // Check if bot still exists and is online
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);
        return bot && target;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_targetGuid;
};

// Remove member from group
class GroupRemoveMemberOperation : public PlayerbotOperation
{
public:
    GroupRemoveMemberOperation(ObjectGuid botGuid, ObjectGuid targetGuid)
        : m_botGuid(botGuid), m_targetGuid(targetGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);

        if (!bot || !target)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Bot is not in a group");
            return false;
        }

        if (!group->IsMember(target->GetGUID()))
        {
            LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Target is not in bot's group");
            return false;
        }

        group->RemoveMember(target->GetGUID());
        LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Removed {} from group", target->GetName());
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupRemoveMember"; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        return bot != nullptr;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_targetGuid;
};

// Convert group to raid
class GroupConvertToRaidOperation : public PlayerbotOperation
{
public:
    GroupConvertToRaidOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Bot is not in a group");
            return false;
        }

        if (group->isRaidGroup())
        {
            LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Group is already a raid");
            return true;  // Success - already in desired state
        }

        group->ConvertToRaid();
        LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Converted group to raid");
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupConvertToRaid"; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        return bot != nullptr;
    }

private:
    ObjectGuid m_botGuid;
};

// Set group leader
class GroupSetLeaderOperation : public PlayerbotOperation
{
public:
    GroupSetLeaderOperation(ObjectGuid botGuid, ObjectGuid newLeaderGuid)
        : m_botGuid(botGuid), m_newLeaderGuid(newLeaderGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* newLeader = ObjectAccessor::FindPlayer(m_newLeaderGuid);

        if (!bot || !newLeader)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupSetLeaderOperation: Bot is not in a group");
            return false;
        }

        if (!group->IsMember(newLeader->GetGUID()))
        {
            LOG_DEBUG("playerbots", "GroupSetLeaderOperation: New leader is not in the group");
            return false;
        }

        group->ChangeLeader(newLeader->GetGUID());
        group->SendUpdate();
        LOG_DEBUG("playerbots", "GroupSetLeaderOperation: Changed leader to {}", newLeader->GetName());
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupSetLeader"; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* newLeader = ObjectAccessor::FindPlayer(m_newLeaderGuid);
        return bot && newLeader;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_newLeaderGuid;
};

// A client packet of a bot or its master that changes a group or other players (group invite and decline, a quest
// shared with the party), handled by the core's own handler on the world thread (map chunks MC34)
class BotPacketOperation : public PlayerbotOperation
{
public:
    BotPacketOperation(ObjectGuid senderGuid, WorldPacket packet) : _senderGuid(senderGuid), _packet(std::move(packet))
    {
    }

    bool Execute() override
    {
        Player* sender = ObjectAccessor::FindPlayer(_senderGuid);
        ClientOpcodeHandler const* handler = opcodeTable[static_cast<OpcodeClient>(_packet.GetOpcode())];
        if (!sender || !handler)
            return false;

        _packet.rpos(0);
        handler->Call(sender->GetSession(), _packet);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _senderGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "BotPacket"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_senderGuid) != nullptr; }

private:
    ObjectGuid _senderGuid;
    WorldPacket _packet;
};

// A bot accepts its group invitation, and what follows the join (AcceptInvitationAction::Accept), on the world thread
class GroupAcceptOperation : public PlayerbotOperation
{
public:
    // answered: the invitation's answer is given (AcceptInvitationAction); grouped: the inviter's name of a person's
    // invite the core refused because the bot is in a group (groups-2 GR18), noted for the bot's plan
    GroupAcceptOperation(ObjectGuid botGuid, bool summon, bool answered = false, std::string grouped = {})
        : _botGuid(botGuid), _summon(summon), _answered(answered), _grouped(std::move(grouped))
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        PlayerbotAI* botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
        if (!botAI)
            return false;

        AcceptInvitationAction accept(botAI, _summon, _answered);
        return _grouped.empty() ? accept.Accept() : accept.NoteGroupedInvite(_grouped);
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupAccept"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    bool _summon;
    bool _answered;
    std::string _grouped;
};

// A bot's "sendmail" (SendMailAction), whole on the world thread: it writes the receiver's mailbox
class SendMailOperation : public PlayerbotOperation
{
public:
    SendMailOperation(ObjectGuid botGuid, ObjectGuid askerGuid, std::string text)
        : _botGuid(botGuid), _askerGuid(askerGuid), _text(std::move(text))
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        PlayerbotAI* botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
        if (!botAI)
            return false;

        // An asker gone by now is not the same as none: nothing happens. One behind a loading screen is still there
        // (as Event::getOwner finds it)
        Player* asker = _askerGuid.IsEmpty() ? nullptr : ObjectAccessor::FindConnectedPlayer(_askerGuid);
        if (!_askerGuid.IsEmpty() && !asker)
            return false;

        SendMailAction action(botAI);
        return action.Execute(Event("sendmail", _text, asker));
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "SendMail"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    ObjectGuid _askerGuid;
    std::string _text;
};

// Groups-2 GR18: a random bot's planner answered a person's invitation (PlannerService's AnswerPersonInvite, the bot's
// map thread); the take or the decline on the world thread (AcceptInvitationAction::AnswerPerson)
class PersonInviteAnswerOperation : public PlayerbotOperation
{
public:
    PersonInviteAnswerOperation(ObjectGuid botGuid, ObjectGuid inviter, bool take, bool grouped, std::string_view reply)
        : _botGuid(botGuid), _inviter(inviter), _take(take), _grouped(grouped), _reply(reply)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(_botGuid);
        PlayerbotAI* botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
        return botAI && AcceptInvitationAction::AnswerPerson(botAI, _inviter, _take, _grouped, _reply);
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "PersonInviteAnswer"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
    ObjectGuid _inviter;
    bool _take;
    bool _grouped;
    std::string _reply;  // Groups-2 GR21: the reply word (the starter's detail)
};

// True when the leader leads a group of exactly requiredSize members, all connected and all members of the arena team:
// the group ArenaGroupFormationOperation formed stands. Read-only; the captain checks it before queuing.
inline bool LeadsCompleteArenaTeamGroup(Player* leader, ArenaTeam const* team, uint32 requiredSize)
{
    Group* group = leader->GetGroup();
    if (!group || group->GetLeaderGUID() != leader->GetGUID() || group->GetMembersCount() != requiredSize)
        return false;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        if (!team->IsMember(slot.guid) || !ObjectAccessor::FindConnectedPlayer(slot.guid))
            return false;
    }

    return true;
}

// map-chunks-2 MD13: a captain's rated arena join, decided on the world thread, where its members' queue state may be
// read wherever they are (BGJoinAction::JoinRatedArena)
class ArenaTeamJoinOperation : public PlayerbotOperation
{
public:
    ArenaTeamJoinOperation(ObjectGuid captainGuid, BattlegroundQueueTypeId queueTypeId)
        : _captainGuid(captainGuid), _queueTypeId(queueTypeId)
    {
    }

    bool Execute() override
    {
        Player* captain = ObjectAccessor::FindPlayer(_captainGuid);
        PlayerbotAI* botAI = captain ? PlayerbotsMgr::instance().GetPlayerbotAI(captain) : nullptr;
        return botAI && BGJoinAction(botAI).JoinRatedArena(_queueTypeId);
    }

    ObjectGuid GetBotGuid() const override { return _captainGuid; }

    std::string GetName() const override { return "ArenaTeamJoin"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(_captainGuid) != nullptr; }

private:
    ObjectGuid _captainGuid;
    BattlegroundQueueTypeId _queueTypeId;
};

// Form arena group (world thread): queued by BGJoinAction::gatherArenaTeam, the only path that forms an arena group.
// forceRepick (Playerbots.ArenaTeam.RepickEachQueue): re-form a standing group with the members given (a new pair)
class ArenaGroupFormationOperation : public PlayerbotOperation
{
public:
    ArenaGroupFormationOperation(ObjectGuid leaderGuid, std::vector<ObjectGuid> memberGuids, uint32 requiredSize,
                                 uint32 arenaTeamId, std::string arenaTeamName, bool forceRepick = false)
        : m_leaderGuid(leaderGuid),
          m_memberGuids(memberGuids),
          m_requiredSize(requiredSize),
          m_arenaTeamId(arenaTeamId),
          m_arenaTeamName(arenaTeamName),
          m_forceRepick(forceRepick)
    {
    }

    bool Execute() override
    {
        PLAYERBOT_CHECK_WORLD_THREAD("ArenaGroupFormationOperation::Execute");

        Player* leader = ObjectAccessor::FindPlayer(m_leaderGuid);
        if (!leader)
        {
            LOG_ERROR("playerbots", "ArenaGroupFormationOperation: Leader not found");
            return false;
        }

        ArenaTeam* arenaTeam = sArenaTeamMgr->GetArenaTeamById(m_arenaTeamId);
        if (!arenaTeam)
            return false;

        // A duplicate (the captain retried before an earlier operation ran): the group stands, keep it. A re-pick
        // keeps it too once an earlier one formed the pair for the next match, and never re-forms a queued group
        if (LeadsCompleteArenaTeamGroup(leader, arenaTeam, m_requiredSize) &&
            (!m_forceRepick || leader->InBattleground() || leader->InBattlegroundQueue() ||
             ArenaTeamFormation::Instance().IsPairFresh(m_arenaTeamId, arenaTeam->GetStats().SeasonGames)))
            return true;

        // Step 1: Remove all members from their existing groups
        for (ObjectGuid const& memberGuid : m_memberGuids)
        {
            Player* member = ObjectAccessor::FindPlayer(memberGuid);
            if (!member)
                continue;

            Group* memberGroup = member->GetGroup();
            if (memberGroup)
            {
                memberGroup->RemoveMember(memberGuid);
                LOG_DEBUG("playerbots", "ArenaGroupFormationOperation: Removed {} from their existing group",
                         member->GetName());
            }
        }

        // Step 2: Disband leader's existing group
        Group* leaderGroup = leader->GetGroup();
        if (leaderGroup)
        {
            leaderGroup->Disband(true);
            LOG_DEBUG("playerbots", "ArenaGroupFormationOperation: Disbanded leader's existing group");
        }

        // Step 3: Create new group with leader
        Group* newGroup = new Group();
        if (!newGroup->Create(leader))
        {
            delete newGroup;
            LOG_ERROR("playerbots", "ArenaGroupFormationOperation: Failed to create arena group for leader {}",
                     leader->GetName());
            return false;
        }

        sGroupMgr->AddGroup(newGroup);
        LOG_INFO("playerbots", "Bot {} <{}>: Leader of <{}>", leader->GetGUID().ToString().c_str(), leader->GetName(),
                 m_arenaTeamName);

        // Step 4: Add members to the new group, up to the team size (the caller filtered them by bracket)
        uint32 addedMembers = 0;
        for (ObjectGuid const& memberGuid : m_memberGuids)
        {
            if (newGroup->GetMembersCount() >= m_requiredSize)
                break;

            Player* member = ObjectAccessor::FindPlayer(memberGuid);
            if (!member)
            {
                LOG_DEBUG("playerbots", "ArenaGroupFormationOperation: Member {} not found, skipping",
                         memberGuid.ToString());
                continue;
            }

            if (newGroup->AddMember(member))
            {
                addedMembers++;
                LOG_DEBUG("playerbots", "ArenaGroupFormationOperation: Added {} to arena group",
                         member->GetName());
            }
            else
                LOG_ERROR("playerbots", "ArenaGroupFormationOperation: Failed to add {} to arena group",
                         member->GetName());
        }

        if (addedMembers == 0)
        {
            // members in a loading screen are not in the world: the captain retries on a later pass
            LOG_INFO("playerbots", "Team #{} <{}> Group is not ready for match (no member could be added)",
                     m_arenaTeamId, m_arenaTeamName);
            newGroup->Disband();
            return false;
        }

        // Step 5: Reset the members' AI; on a test server they come to the leader
        for (ObjectGuid const& memberGuid : m_memberGuids)
        {
            Player* member = ObjectAccessor::FindPlayer(memberGuid);
            if (!member || !newGroup->IsMember(memberGuid))
                continue;

            PlayerbotAI* memberBotAI = PlayerbotsMgr::instance().GetPlayerbotAI(member);
            if (memberBotAI)
                memberBotAI->Reset();

            // A group queues for an arena from wherever its members are; in a living world nobody is moved for it
            if (BotKind::LivingWorld())
                continue;

            member->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
            member->TeleportTo(leader->GetMapId(), leader->GetPositionX(), leader->GetPositionY(),
                              leader->GetPositionZ(), 0);

            LOG_INFO("playerbots", "Bot {} <{}>: Member of <{}>", member->GetGUID().ToString().c_str(),
                     member->GetName().c_str(), m_arenaTeamName.c_str());
        }

        // Check if we have enough members
        if (newGroup->GetMembersCount() < m_requiredSize)
        {
            LOG_INFO("playerbots", "Team #{} <{}> Group is not ready for match (not enough members: {}/{})",
                    m_arenaTeamId, m_arenaTeamName, newGroup->GetMembersCount(), m_requiredSize);
            newGroup->Disband();
            return false;
        }

        LOG_INFO("playerbots", "Team #{} <{}> Group is ready for match with {} members",
                m_arenaTeamId, m_arenaTeamName, newGroup->GetMembersCount());

        if (ArenaTeamFormation::IsActive())
        {
            ArenaTeamFormation::Instance().OnPairFormed(m_arenaTeamId, arenaTeam->GetStats().SeasonGames);
            std::string pair;
            for (Group::MemberSlot const& slot : newGroup->GetMemberSlots())
                pair += (pair.empty() ? "" : ", ") + slot.name;

            LOG_INFO("playerbots", "Arena formation: {} pair {}", m_arenaTeamName, pair);
        }
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_leaderGuid; }

    uint32 GetPriority() const override { return 60; }  // Very high priority (arena/BG operations)

    std::string GetName() const override { return "ArenaGroupFormation"; }

    bool IsValid() const override
    {
        Player* leader = ObjectAccessor::FindPlayer(m_leaderGuid);
        return leader != nullptr;
    }

private:
    ObjectGuid m_leaderGuid;
    std::vector<ObjectGuid> m_memberGuids;
    uint32 m_requiredSize;
    uint32 m_arenaTeamId;
    std::string m_arenaTeamName;
    bool m_forceRepick;
};

// A bot joins an arena queue, alone or with the group it leads (world thread): queued by BGJoinAction::JoinQueue
class ArenaJoinOperation : public PlayerbotOperation
{
public:
    ArenaJoinOperation(ObjectGuid botGuid, uint8 arenaType, bool asGroup)
        : m_botGuid(botGuid), m_arenaType(arenaType), m_asGroup(asGroup)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        if (!ArenaJoins::MayAsk(bot, m_asGroup))
            return false;

        return ArenaJoins::Instance().Join(bot, m_arenaType, false, m_asGroup).empty();
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 60; }

    std::string GetName() const override { return "ArenaJoin"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    uint8 m_arenaType;
    bool m_asGroup;
};

// Add player bot operation (for logging in bots from map threads)
class AddPlayerBotOperation : public PlayerbotOperation
{
public:
    AddPlayerBotOperation(ObjectGuid botGuid, uint32 masterAccountId)
        : m_botGuid(botGuid), m_masterAccountId(masterAccountId)
    {
    }

    bool Execute() override
    {
        sRandomPlayerbotMgr.AddPlayerBot(m_botGuid, m_masterAccountId);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }  // High priority

    std::string GetName() const override { return "AddPlayerBot"; }

    bool IsValid() const override
    {
        return !ObjectAccessor::FindConnectedPlayer(m_botGuid);
    }

private:
    ObjectGuid m_botGuid;
    uint32 m_masterAccountId;
};

// Bot logout operation (for logging out bots from map threads). The holder is picked when the operation runs: the
// master's PlayerbotMgr if it holds the bot (alt/addclass bots), else the random bot manager (random bots, also when
// a real player is their master, as in HireAction). LogoutPlayerBot does nothing when that holder does not hold the
// bot, so a second operation queued for the same bot is harmless.
// Known window (< 50 ms, user-triggered): if `.playerbots bot add` runs for this bot while the operation is queued,
// AddPlayerBot returns (the bot is still in the world) and this operation then logs the bot out.
class BotLogoutOperation : public PlayerbotOperation
{
public:
    explicit BotLogoutOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot)
            return false;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI)
            return false;

        Player* master = botAI->GetMaster();
        PlayerbotMgr* masterBotMgr = master ? GET_PLAYERBOT_MGR(master) : nullptr;
        if (masterBotMgr && masterBotMgr->GetPlayerBot(m_botGuid))
            masterBotMgr->LogoutPlayerBot(m_botGuid);
        else
            sRandomPlayerbotMgr.LogoutPlayerBot(m_botGuid);

        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 60; }
    std::string GetName() const override { return "BotLogout"; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        return bot && GET_PLAYERBOT_AI(bot);
    }

private:
    ObjectGuid m_botGuid;
};

class OnBotLoginOperation : public PlayerbotOperation
{
public:
    OnBotLoginOperation(ObjectGuid botGuid, uint32 masterAccountId)
        : m_botGuid(botGuid), m_masterAccountId(masterAccountId)
    {
    }

    bool Execute() override
    {
        bool wanted = PlayerbotHolder::FinishPendingLogin(m_botGuid);

        // find and verify bot still exists, a real player can have taken its place
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot || !bot->GetSession()->IsHeadless())
            return false;

        PlayerbotHolder* holder = &RandomPlayerbotMgr::instance();
        if (m_masterAccountId)
        {
            WorldSession* masterSession = sWorldSessionMgr->FindSession(m_masterAccountId);
            Player* masterPlayer = masterSession ? masterSession->GetPlayer() : nullptr;
            if (PlayerbotHolder* mgr = masterPlayer ? PlayerbotsMgr::instance().GetPlayerbotMgr(masterPlayer) : nullptr)
                holder = mgr;
            else
                wanted = false;  // the master left meanwhile
        }

        // An unwanted bot logs in and out again: the logout needs the bot in a holder, with its AI
        holder->OnBotLogin(bot);
        if (!wanted)
            holder->LogoutPlayerBot(m_botGuid);

        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 100; }
    std::string GetName() const override { return "OnBotLogin"; }

    // Always run: the pending login ends here even when the character is gone
    bool IsValid() const override { return true; }

private:
    ObjectGuid m_botGuid;
    uint32 m_masterAccountId = 0;
};

class ArenaTeamAssignOperation : public PlayerbotOperation
{
public:
    explicit ArenaTeamAssignOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        RandomPlayerbotFactory::AssignBotToArenaTeamInternal(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "ArenaTeamAssign"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
};

// A rated arena match's end (BotArenaTeams::QueueMatchEnd): the bots' losses in their teams
class ArenaMatchEndOperation : public PlayerbotOperation
{
public:
    explicit ArenaMatchEndOperation(std::vector<BotArenaTeams::MatchPlayer> players) : m_players(std::move(players)) {}

    bool Execute() override
    {
        BotArenaTeams::Instance().OnMatchEnd(m_players);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_players.front().Guid; }

    std::string GetName() const override { return "ArenaMatchEnd"; }

    bool IsValid() const override { return true; }

private:
    std::vector<BotArenaTeams::MatchPlayer> m_players;
};

// A real player's arena team invite to a bot (ArenaTeamAcceptAction): the hidden acceptance rule reads the acquaintance
// map and joins the team, so it runs on the world thread
class ArenaTeamRecruitOperation : public PlayerbotOperation
{
public:
    ArenaTeamRecruitOperation(ObjectGuid botGuid, ObjectGuid inviterGuid)
        : m_botGuid(botGuid), m_inviterGuid(inviterGuid)
    {
    }

    bool Execute() override
    {
        ArenaRecruit::ProcessInvite(m_botGuid, m_inviterGuid);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "ArenaTeamRecruit"; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_inviterGuid;
};

#endif
