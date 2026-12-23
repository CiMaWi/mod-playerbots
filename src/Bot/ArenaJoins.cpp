/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaJoins.h"

#include "ArenaQueueJoin.h"
#include "ArenaTeam.h"
#include "Log.h"
#include "Player.h"
#include "StringFormat.h"
#include "ThreadCheck.h"

namespace
{
std::string RefusalText(GroupJoinBattlegroundResult error)
{
    switch (error)
    {
        case ERR_ARENA_TEAM_PARTY_SIZE:
            return "the group has not the arena's size";
        case ERR_BATTLEGROUND_TOO_MANY_QUEUES:
            return "a member has no free queue slot";
        case ERR_BATTLEGROUND_JOIN_RANGE_INDEX:
            return "the members' levels are in different brackets";
        case ERR_BATTLEGROUND_JOIN_TIMED_OUT:
            return "the members are of both factions";
        case ERR_BATTLEGROUND_JOIN_FAILED:
            return "a member is offline, in a match, in the queue or not of the team";
        case ERR_LFG_CANT_USE_BATTLEGROUND:
            return "a member uses the dungeon finder";
        case ERR_IN_RANDOM_BG:
        case ERR_IN_NON_RANDOM_BG:
            return "a member waits for a battleground";
        default:
            return Acore::StringFormat("result {}", static_cast<int32>(error));
    }
}

std::string ReasonText(ArenaJoinResult const& result)
{
    switch (result.Status)
    {
        case ArenaJoinStatus::Joined:
            return {};
        case ArenaJoinStatus::Unavailable:
            return "arenas are not available";
        case ArenaJoinStatus::NoBracket:
            return "no arena bracket for the level";
        case ArenaJoinStatus::AlreadyQueued:
            return "the leader is in a queue";
        case ArenaJoinStatus::NotLeader:
            return "not a group leader";
        case ArenaJoinStatus::NoSeason:
            return "no arena season in progress";
        case ArenaJoinStatus::NoTeam:
            return "the leader has no arena team of this size";
        case ArenaJoinStatus::InBattleground:
            return "the leader is in a battleground or arena";
        case ArenaJoinStatus::Refused:
            break;
    }

    return RefusalText(result.Error);
}
}  // namespace

std::string ArenaJoins::Join(Player* player, uint8 arenaType, bool rated, bool asGroup, ObjectGuid battlemaster)
{
    PLAYERBOT_CHECK_WORLD_THREAD("ArenaJoins::Join");
    std::string const reason =
        ReasonText(JoinArenaQueue(player, battlemaster, ArenaTeam::GetSlotByType(arenaType), asGroup, rated));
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
