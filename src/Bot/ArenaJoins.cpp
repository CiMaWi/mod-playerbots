/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaJoins.h"

#include <string_view>

#include "ArenaQueueJoin.h"
#include "ArenaTeam.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "Player.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "WorldLog.h"

namespace
{
// Why a join was refused: the world log's word and the text for people
struct Refusal
{
    std::string_view Word;
    std::string Text;
};

Refusal RefusalOf(GroupJoinBattlegroundResult error)
{
    switch (error)
    {
        case ERR_ARENA_TEAM_PARTY_SIZE:
            return {"party_size", "the group has not the arena's size"};
        case ERR_BATTLEGROUND_TOO_MANY_QUEUES:
            return {"no_slot", "a member has no free queue slot"};
        case ERR_BATTLEGROUND_JOIN_RANGE_INDEX:
            return {"brackets", "the members' levels are in different brackets"};
        case ERR_BATTLEGROUND_JOIN_TIMED_OUT:
            return {"factions", "the members are of both factions"};
        case ERR_BATTLEGROUND_JOIN_FAILED:
            return {"member", "a member is offline, in a match, in the queue or not of the team"};
        case ERR_LFG_CANT_USE_BATTLEGROUND:
            return {"dungeon_finder", "a member uses the dungeon finder"};
        case ERR_IN_RANDOM_BG:
        case ERR_IN_NON_RANDOM_BG:
            return {"battleground_queue", "a member waits for a battleground"};
        default:
            return {"other", Acore::StringFormat("result {}", static_cast<int32>(error))};
    }
}

Refusal RefusalOf(ArenaJoinResult const& result)
{
    switch (result.Status)
    {
        case ArenaJoinStatus::Joined:
            return {};
        case ArenaJoinStatus::Unavailable:
            return {"unavailable", "arenas are not available"};
        case ArenaJoinStatus::NoBracket:
            return {"no_bracket", "no arena bracket for the level"};
        case ArenaJoinStatus::AlreadyQueued:
            return {"queued", "the leader is in a queue"};
        case ArenaJoinStatus::NotLeader:
            return {"not_leader", "not a group leader"};
        case ArenaJoinStatus::NoSeason:
            return {"no_season", "no arena season in progress"};
        case ArenaJoinStatus::NoTeam:
            return {"no_team", "the leader has no arena team of this size"};
        case ArenaJoinStatus::InBattleground:
            return {"in_match", "the leader is in a battleground or arena"};
        case ArenaJoinStatus::Refused:
            break;
    }

    return RefusalOf(result.Error);
}
}  // namespace

bool ArenaJoins::MayAsk(Player* player, bool asGroup)
{
    PLAYERBOT_CHECK_WORLD_THREAD("ArenaJoins::MayAsk");
    if (TeamActivity::Instance().IsQueueBlocked(player))
        return false;

    auto const inOpenWorld = [](Player const* who) { return who && who->FindMap() && !who->FindMap()->Instanceable(); };
    if (!inOpenWorld(player))
        return false;

    if (Group* const group = asGroup ? player->GetGroup() : nullptr)
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (!inOpenWorld(ref->GetSource()))
                return false;

    return true;
}

std::string ArenaJoins::Join(Player* player, uint8 arenaType, bool rated, bool asGroup)
{
    PLAYERBOT_CHECK_WORLD_THREAD("ArenaJoins::Join");
    Refusal const refusal =
        RefusalOf(JoinArenaQueue(player, ObjectGuid::Empty, ArenaTeam::GetSlotByType(arenaType), asGroup, rated));
    std::string const& reason = refusal.Text;
    WorldLog::Decision(player, WorldLogFormat::DecisionKind::Arena, reason.empty() ? "join" : "refused", refusal.Word,
                       arenaType, {{"rated", rated ? 1.0f : 0.0f}});
    if (reason.empty())
    {
        ++_joined;
        LOG_INFO("playerbots", "Bot {} {}:{} <{}> queued {}v{} {}", player->GetGUID().ToString(),
                 player->GetTeamId() == TEAM_ALLIANCE ? "A" : "H", player->GetLevel(), player->GetName(), arenaType,
                 arenaType, rated ? "Rated Arena" : "Arena");
    }
    else
    {
        ++_refusedTotal;
        ++_refused[reason];
        LOG_DEBUG("playerbots", "Arena queue {}v{} {} refused {}: {}", arenaType, arenaType,
                  rated ? "rated" : "skirmish", player->GetName(), reason);
    }

    return reason;
}

std::string ArenaJoins::StatusText() const
{
    std::string reasons;
    for (auto const& [reason, count] : _refused)
        reasons += Acore::StringFormat("{}{} {}", reasons.empty() ? "" : ", ", reason, count);

    return Acore::StringFormat("{} joined, {} refused{}", _joined, _refusedTotal,
                               reasons.empty() ? "" : " (" + reasons + ")");
}
