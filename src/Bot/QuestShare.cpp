/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestShare.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <variant>

#include "AcceptQuestAction.h"
#include "Event.h"
#include "FriendMgr.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "NewRpgInfo.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestGroupBoard.h"
#include "QuestGroupBoardState.h"
#include "QuestGroupRules.h"
#include "QuestPackets.h"
#include "TravelGraph.h"
#include "WorldLog.h"
#include "WorldPacket.h"

namespace QuestShare
{

// Why a member of the sharer's group on its map does not take a shared quest: the core's push checks in their order
// (WorldSession::HandlePushQuestToParty, whose answers go to the sharer's client), the game's take check split by the
// part that fails; null when the push offers it to the member. A bot no client plays has no log limit (the fork's
// "no limit" mark, questing WQ40), so `log_full` is a player's; its own limits are the quest log's rule (log_rule)
char const* ShareRefusal(Player* member, Quest const* quest)
{
    if (!member->SatisfyQuestStatus(quest, false))
        return "have";
    if (member->GetQuestStatus(quest->GetQuestId()) == QUEST_STATUS_COMPLETE)
        return "finished";
    if (!member->CanTakeQuest(quest, false))
    {
        if (!member->SatisfyQuestLevel(quest, false))
            return "level";
        if (!member->SatisfyQuestPreviousQuest(quest, false) || !member->SatisfyQuestPrevChain(quest, false))
            return "prerequisite";
        return "cant_take";
    }
    if (!member->SatisfyQuestLog(false))
        return "log_full";
    if (member->GetDivider())
        return "busy";
    return nullptr;
}

// World thread: the holder shares the quest with its group as a player does: the core's push offers it to each member
// on its map, and each bot it offered it to accepts by its own check (AcceptQuestShareAction: the game's take and the
// quest log's rule). Rows: `decision:share given` on the holder (value the members on its map, ref the quest) and, on
// each bot member, `taken` (reason `named`: its plan named the share, `party`: offered with the party) or `refused`
// with the reason (ShareRefusal's, or `log_rule`: the bot's own accept, the quest log's rule, refused). Answers the
// members on its map (guids)
std::vector<uint64> GiveShare(Player* holder, uint32 questId, uint64 named)
{
    std::vector<uint64> reached;
    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    Group* group = holder->GetGroup();
    if (!quest || !group || !holder->CanShareQuest(questId))
        return reached;
    std::vector<std::pair<Player*, char const*>> members;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == holder || !member->IsInMap(holder))
            continue;
        members.emplace_back(member, ShareRefusal(member, quest));
    }
    WorldLog::Decision(holder, WorldLogFormat::DecisionKind::Share, "given", "plan", static_cast<float>(members.size()),
                       {}, questId);
    WorldPacket packet(CMSG_PUSHQUESTTOPARTY);
    packet << questId;
    WorldPackets::Quest::PushQuestToParty push(std::move(packet));
    push.Read();
    holder->GetSession()->HandlePushQuestToParty(push);
    for (auto const& [member, refusal] : members)
    {
        uint64 const guid = member->GetGUID().GetRawValue();
        reached.push_back(guid);
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        if (!botAI)
            continue;  // a player's client answers its own offer
        char const* why = refusal;
        if (!why && member->GetDivider() == holder->GetGUID())
        {
            WorldPacket offer(CMSG_PUSHQUESTTOPARTY);
            offer << questId;
            AcceptQuestShareAction accept(botAI);
            accept.Execute(Event("accept quest share", offer, holder));
        }
        if (!why && member->FindQuestSlot(questId) >= member->GetQuestLogSize())
            why = "log_rule";
        if (why)
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::Share, "refused", why, 0.0f, {}, questId);
        else
        {
            // WS20c (WS.81): the value is the receiver's yellow count, the one its log rule read
            Planner::Goals::RoutePlan const* const applied =
                botAI->planner.goals && botAI->planner.goals->plan ? &botAI->planner.goals->plan->route : nullptr;
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::Share, "taken", guid == named ? "named" : "party",
                               applied ? static_cast<float>(applied->yellowTakes) : 0.0f, {}, questId);
        }
    }
    LOG_INFO("playerbots", "Quest group: {} shared quest {} with {} members", holder->GetName(), questId,
             members.size());
    return reached;
}
}  // namespace QuestShare

void QuestGroupBoard::GiveShares(uint32 now)
{
    _state->lastShareCheck = now;
    std::vector<State::PendingShare> pending;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        pending = _state->pendingShares;
    }
    // (member, quest): offered, or nothing more to give (a share given reaches every member on the holder's map)
    std::vector<std::pair<uint64, uint32>> settled;
    auto const isSettled = [&settled](uint64 member, uint32 quest)
    { return std::find(settled.begin(), settled.end(), std::make_pair(member, quest)) != settled.end(); };
    for (State::PendingShare const& share : pending)
    {
        if (isSettled(share.recipient, share.quest))
            continue;
        Player* recipient = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.recipient));
        Player* holder = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.holder));
        Group* group = recipient ? recipient->GetGroup() : nullptr;
        if (!holder || !group || holder->GetGroup() != group || group->GetGUID().GetCounter() != share.group ||
            !recipient->IsInWorld() || !holder->IsInWorld() ||
            recipient->FindQuestSlot(share.quest) < recipient->GetQuestLogSize() ||
            holder->FindQuestSlot(share.quest) >= holder->GetQuestLogSize())
        {
            settled.emplace_back(share.recipient, share.quest);
            continue;
        }
        if (!holder->IsWithinDistInMap(recipient, SHARE_YARDS))
            continue;
        for (uint64 member : QuestShare::GiveShare(holder, share.quest, share.recipient))
            settled.emplace_back(member, share.quest);
        settled.emplace_back(share.recipient, share.quest);
    }
    if (settled.empty())
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    std::erase_if(_state->pendingShares,
                  [&isSettled](State::PendingShare const& share) { return isSettled(share.recipient, share.quest); });
    for (auto const& [member, quest] : settled)
    {
        auto const group = _state->memberGroup.find(member);
        if (group == _state->memberGroup.end())
            continue;
        auto const entry = _state->groups.find(group->second);
        if (entry == _state->groups.end())
            continue;
        auto const own = entry->second.members.find(member);
        if (own != entry->second.members.end() &&
            std::find(own->second.offered.begin(), own->second.offered.end(), quest) == own->second.offered.end())
            own->second.offered.push_back(quest);
    }
    _sharesDue.store(static_cast<uint32>(_state->pendingShares.size()), std::memory_order_relaxed);
}

bool QuestGroupAssist::LookOwns(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (botAI->GetState() != BOT_STATE_NON_COMBAT || bot->IsInCombat() || !bot->GetGroup())
        return false;
    auto const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!quest || !quest->order || bot->GetMap()->Instanceable())
        return false;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    return purpose && GroupPurposeRules::MembersPlayFree(purpose->kind);
}
