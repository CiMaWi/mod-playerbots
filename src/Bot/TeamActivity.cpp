/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TeamActivity.h"

#include <algorithm>
#include <array>
#include <utility>

#include "ArenaTeam.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "LFGMgr.h"
#include "LadderConfig.h"
#include "LoadoutGrantRules.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "StringFormat.h"
#include "ThreadCheck.h"

using TeamActivityRules::Claims;

namespace
{
constexpr size_t MaxContacts = 10000;

uint32 UnixNow() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

bool GroupedWithRealPlayer(Player* player)
{
    // In a battleground the original group is the player's own one
    for (Group* group : {player->GetGroup(), player->GetOriginalGroup()})
    {
        if (!group)
            continue;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (member && !GET_PLAYERBOT_AI(member))
                return true;
        }
    }

    return false;
}
}  // namespace

char const* TeamActivity::WithRealPlayer(Player* player)
{
    if (GroupedWithRealPlayer(player))
        return "is grouped with";

    if (player->duel && player->duel->Opponent && IsRealPlayer(player->duel->Opponent))
        return "duels";

    if (Player* trader = player->GetTrader(); trader && IsRealPlayer(trader))
        return "trades with";

    if (Battleground* bg = player->GetBattleground())
        for (auto const& [guid, other] : bg->GetPlayers())
            if (other && IsRealPlayer(other))
                return "is in a battleground or arena with";

    return nullptr;
}

TeamActivityRules::Facts TeamActivity::FactsOf(ArenaTeam* team) const
{
    TeamActivityRules::Facts facts;
    facts.Moving = Holds(team->GetId(), Claims::Kind::Move);
    facts.Reserved = Holds(team->GetId(), Claims::Kind::Match);
    for (ArenaTeamMember const& member : team->GetMembers())
    {
        if (Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid))
        {
            facts.Playing = facts.Playing || player->InBattleground();
            facts.Queued = facts.Queued || player->InBattlegroundQueue();
        }
    }

    facts.Pinned = IsPinned(team);
    return facts;
}

std::string TeamActivity::Describe(ArenaTeam* team, State state) const
{
    switch (state)
    {
        case State::Free:
            return "free";
        case State::Moving:
            return "moving between servers";
        case State::Playing:
            return "a member is in a battleground or arena";
        case State::Reserved:
            return "picked by the matchmaker";
        case State::Queued:
            return "a member is in a battleground or arena queue";
        case State::Pinned:
        {
            std::string why;
            IsPinned(team, &why);
            return "pinned: " + why;
        }
    }

    return "?";
}

TeamActivity::State TeamActivity::StateOf(ArenaTeam* team, std::string* reason) const
{
    State const state = TeamActivityRules::StateOf(FactsOf(team));
    if (reason)
        *reason = Describe(team, state);

    return state;
}

bool TeamActivity::MayTake(ArenaTeam* team, Use use, std::string* reason) const
{
    State const obstacle = TeamActivityRules::Obstacle(FactsOf(team), use);
    if (reason)
        *reason = Describe(team, obstacle);

    return obstacle == State::Free;
}

bool TeamActivity::Take(uint32 teamId, Claims::Kind kind)
{
    std::lock_guard<std::mutex> guard(_lock);
    bool const taken = _claims.Take(teamId, kind);
    _anyClaim.store(!_claims.Empty(), std::memory_order_relaxed);
    return taken;
}

void TeamActivity::Release(uint32 teamId, Claims::Kind kind)
{
    std::lock_guard<std::mutex> guard(_lock);
    _claims.Release(teamId, kind);
    _anyClaim.store(!_claims.Empty(), std::memory_order_relaxed);
}

bool TeamActivity::Holds(uint32 teamId, Claims::Kind kind) const
{
    if (!_anyClaim.load(std::memory_order_relaxed))
        return false;

    std::lock_guard<std::mutex> guard(_lock);
    return _claims.Holds(teamId, kind);
}

bool TeamActivity::Reserve(uint32 teamId) { return Take(teamId, Claims::Kind::Match); }

void TeamActivity::Unreserve(uint32 teamId) { Release(teamId, Claims::Kind::Match); }

bool TeamActivity::StartMove(uint32 teamId) { return Take(teamId, Claims::Kind::Move); }

void TeamActivity::EndMove(uint32 teamId) { Release(teamId, Claims::Kind::Move); }

bool TeamActivity::IsMoving(uint32 teamId) const { return Holds(teamId, Claims::Kind::Move); }

void TeamActivity::SetKept(std::unordered_set<uint32> teamIds)
{
    std::lock_guard<std::mutex> guard(_lock);
    _kept = std::move(teamIds);
    _anyKept.store(!_kept.empty(), std::memory_order_relaxed);
}

bool TeamActivity::IsQueueBlocked(Player* bot) const
{
    bool const draining = IsDraining();
    if (!draining && !_anyClaim.load(std::memory_order_relaxed) && !_anyKept.load(std::memory_order_relaxed))
        return false;

    std::array<uint32, LoadoutGrantRules::ARENA_TEAM_SLOTS> teams{};
    for (uint8 slot = 0; slot < teams.size(); ++slot)
        teams[slot] = bot->GetArenaTeamId(slot);

    if (std::all_of(teams.begin(), teams.end(), [](uint32 teamId) { return !teamId; }))
        return false;

    std::lock_guard<std::mutex> guard(_lock);
    for (uint32 const teamId : teams)
        if (teamId && (draining || _claims.IsHeld(teamId) || _kept.contains(teamId)))
            return true;

    return false;
}

void TeamActivity::Pin(uint32 teamId, uint32 until)
{
    if (until)
        _gmPins[teamId] = until;
    else
        _gmPins.erase(teamId);
}

uint32 TeamActivity::ContactCount()
{
    Prune(UnixNow());
    return static_cast<uint32>(_contacts.size());
}

void TeamActivity::NoteContact(uint32 botLowGuid, uint32 now)
{
    if (!sPlayerbotAIConfig.Ladder.ContactMinutes || sPlayerbotAIConfig.Ladder.Role == LADDER_ROLE_OFF)
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("TeamActivity::NoteContact");
    if (_contacts.size() >= MaxContacts && !_contacts.contains(botLowGuid))
    {
        Prune(now);
        if (_contacts.size() >= MaxContacts)
            return;
    }

    _contacts[botLowGuid] = now;
}

void TeamActivity::Prune(uint32 now)
{
    uint32 const window = sPlayerbotAIConfig.Ladder.ContactMinutes * MINUTE;
    std::erase_if(_contacts, [now, window](auto const& contact) { return now - contact.second >= window; });
    std::erase_if(_gmPins, [now](auto const& pin) { return now >= pin.second; });
}

bool TeamActivity::IsPinned(ArenaTeam* team, std::string* reason) const
{
    uint32 const now = UnixNow();
    if (auto const it = _gmPins.find(team->GetId()); it != _gmPins.end() && now < it->second)
    {
        if (reason)
            *reason = Acore::StringFormat("GM pin, {} s left", it->second - now);

        return true;
    }

    uint32 const window = sPlayerbotAIConfig.Ladder.ContactMinutes * MINUTE;
    for (ArenaTeamMember const& member : team->GetMembers())
    {
        if (Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid))
        {
            if (char const* what = WithRealPlayer(player))
            {
                if (reason)
                    *reason = Acore::StringFormat("{} {} a real player", member.Name, what);

                return true;
            }
        }

        auto const it = _contacts.find(member.Guid.GetCounter());
        if (it != _contacts.end() && now - it->second < window)
        {
            if (reason)
                *reason = Acore::StringFormat("{} had a direct contact with a real player {} s ago", member.Name,
                                              now - it->second);

            return true;
        }
    }

    return false;
}

// Invited from a queue: the slot's instance id (STATUS_WAIT_JOIN). Player::IsInvitedForBattlegroundInstance() without
// an id is set only at the port accept, when the player is already in the battleground
bool TeamActivity::HasBattlegroundInvite(Player* player)
{
    for (uint32 i = 0; i < PLAYER_MAX_BATTLEGROUND_QUEUES; ++i)
    {
        BattlegroundQueueTypeId const queueTypeId = player->GetBattlegroundQueueTypeId(i);
        if (queueTypeId != BATTLEGROUND_QUEUE_NONE && player->IsInvitedForBattlegroundQueueType(queueTypeId))
            return true;
    }

    return false;
}

// The core's leave-queue path (WorldSession::HandleBattleFieldPortOpcode, action 0) for every queue the player is in
// but not invited from. World thread (the queue update runs there too). A rated group not invited yet leaves as a
// whole (BattlegroundQueue::RemovePlayer); without an invite the leave counts no loss and writes no deserter row
void TeamActivity::LeaveBattlegroundQueues(Player* player, char const* reason)
{
    for (uint32 i = 0; i < PLAYER_MAX_BATTLEGROUND_QUEUES; ++i)
    {
        BattlegroundQueueTypeId const queueTypeId = player->GetBattlegroundQueueTypeId(i);
        if (queueTypeId == BATTLEGROUND_QUEUE_NONE || player->IsInvitedForBattlegroundQueueType(queueTypeId))
            continue;

        BattlegroundQueue& queue = sBattlegroundMgr->GetBattlegroundQueue(queueTypeId);
        GroupQueueInfo ginfo;
        bool const queued = queue.GetPlayerGroupInfoData(player->GetGUID(), &ginfo);
        if (queued)
            queue.RemovePlayer(player->GetGUID(), true);

        player->RemoveBattlegroundQueueId(queueTypeId);
        if (!queued)
            continue;

        if (Battleground* bg = sBattlegroundMgr->GetBattlegroundTemplate(ginfo.BgTypeId))
        {
            WorldPacket data;
            sBattlegroundMgr->BuildBattlegroundStatusPacket(&data, bg, i, STATUS_NONE, 0, 0, 0, TEAM_NEUTRAL);
            player->SendDirectMessage(&data);
        }

        // As the port handler: a battleground queue is updated, an arena queue is not
        if (!ginfo.ArenaType)
            sBattlegroundMgr->ScheduleQueueUpdate(ginfo.ArenaMatchmakerRating, ginfo.ArenaType, queueTypeId,
                                                  ginfo.BgTypeId, BattlegroundBracketId(ginfo.BracketId));

        LOG_INFO("playerbots", "Ladder: {} left the {} queue ({})", player->GetName(),
                 ginfo.ArenaType ? "arena" : "battleground", reason);
    }
}

char const* TeamActivity::MemberBusyReason(Player* member)
{
    if (member->InBattleground() || member->InArena())
        return "is in a battleground or arena";

    if (member->InBattlegroundQueue())
        return "is in a battleground queue";

    if (Map* map = member->FindMap(); map && (map->IsDungeon() || map->IsRaid()))
        return "is in a dungeon or raid";

    switch (sLFGMgr->GetState(member->GetGUID()))
    {
        case lfg::LFG_STATE_ROLECHECK:
        case lfg::LFG_STATE_QUEUED:
        case lfg::LFG_STATE_PROPOSAL:
        case lfg::LFG_STATE_BOOT:
        case lfg::LFG_STATE_DUNGEON:
            return "is in the dungeon finder";
        default:
            break;
    }

    if (member->IsBeingTeleported())
        return "is teleporting";

    if (Instance().IsDraining())
        return "may not queue (the ladder is drained)";

    // GC5 (GR.23): no team takes a bot out of the user's group, duel or trade
    return WithRealPlayer(member) ? "is with a player (group, duel, trade or battleground)" : nullptr;
}
