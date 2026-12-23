/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Matchmaker.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

#include "AllBattlegroundScript.h"
#include "ArenaJoins.h"
#include "ArenaTeam.h"
#include "ArenaTeamConfig.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "BotArenaTeams.h"
#include "BotKind.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Group.h"
#include "KeptTeams.h"
#include "LadderConfig.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Random.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"
#include "WorldLog.h"

namespace
{
constexpr uint32 CheckIntervalMs = 500;
constexpr uint32 NoCandidateRetryMs = 5 * IN_MILLISECONDS;
// A team that logs in for a player is waited for at most this long
constexpr uint32 BringMaxMs = 60 * IN_MILLISECONDS;
constexpr size_t MaxPickRecords = 20;

uint32 UnixNow() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

uint32 Distance(uint32 a, uint32 b) { return a > b ? a - b : b - a; }

BattlegroundQueueTypeId ArenaQueueType(uint8 arenaType)
{
    return BattlegroundMgr::BGQueueTypeId(BATTLEGROUND_AA, arenaType);
}

PvPDifficultyEntry const* ArenaBracket(uint32 level)
{
    Battleground* arena = sBattlegroundMgr->GetBattlegroundTemplate(BATTLEGROUND_AA);
    return arena ? GetBattlegroundBracketByLevel(arena->GetMapId(), level) : nullptr;
}

// In the arena queue and not invited yet
bool WaitsInQueue(Player* player, BattlegroundQueueTypeId queueTypeId)
{
    return player->InBattlegroundQueueForBattlegroundQueueType(queueTypeId) &&
           !player->IsInvitedForBattlegroundQueueType(queueTypeId);
}

bool InvitedOrPlaying(Player* player, BattlegroundQueueTypeId queueTypeId)
{
    return player->InBattleground() || player->IsInvitedForBattlegroundQueueType(queueTypeId);
}

uint32 AverageMmr(ArenaTeam* team)
{
    uint32 sum = 0;
    for (ArenaTeamMember const& member : team->GetMembers())
        sum += member.MatchMakerRating;

    return team->GetMembersSize() ? sum / team->GetMembersSize() : 0;
}
}  // namespace

MatchmakerPick Matchmaker::Pick(uint32 mmr, bool rated, uint32 waitSeconds,
                                std::vector<MatchmakerCandidate> const& candidates, std::vector<uint32> const& recent,
                                MatchmakerSettings const& settings, float roll)
{
    MatchmakerPick const ladder = PickAmong(mmr, rated, waitSeconds, candidates, recent, settings, roll, false);
    return ladder.Index >= 0 ? ladder : PickAmong(mmr, rated, waitSeconds, candidates, recent, settings, roll, true);
}

MatchmakerPick Matchmaker::PickAmong(uint32 mmr, bool rated, uint32 waitSeconds,
                                     std::vector<MatchmakerCandidate> const& candidates,
                                     std::vector<uint32> const& recent, MatchmakerSettings const& settings, float roll,
                                     bool world)
{
    MatchmakerPick result;
    // First without every recent opponent; when only those are left, without the newest one
    for (size_t const skipped : {recent.size(), std::min<size_t>(recent.size(), 1)})
    {
        auto const recentBegin = recent.end() - static_cast<std::ptrdiff_t>(skipped);
        std::vector<std::pair<size_t, uint32>> eligible;  // index, MMR distance
        uint32 nearest = std::numeric_limits<uint32>::max();
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            MatchmakerCandidate const& candidate = candidates[i];
            if (candidate.Busy || candidate.Pinned || candidate.World != world ||
                std::find(recentBegin, recent.end(), candidate.TeamId) != recent.end())
                continue;

            uint32 const distance = rated ? Distance(mmr, candidate.Mmr) : 0;
            eligible.emplace_back(i, distance);
            nearest = std::min(nearest, distance);
        }

        if (eligible.empty())
            continue;

        uint32 window = 0;
        if (rated)
        {
            window = std::max<uint32>(settings.Window + settings.WindowGrowth * waitSeconds, 1);
            result.Widened = window < nearest;
            while (window < nearest)
                window =
                    window > std::numeric_limits<uint32>::max() / 2 ? std::numeric_limits<uint32>::max() : window * 2;
        }

        std::vector<std::pair<size_t, double>> weighted;
        double total = 0.0;
        for (auto const& [index, distance] : eligible)
        {
            if (rated && distance > window)
                continue;

            double const scaled = static_cast<double>(distance) / std::max<uint32>(settings.MmrWidth, 1);
            double const weight = 1.0 / (1.0 + scaled * scaled);
            weighted.emplace_back(index, weight);
            total += weight;
        }

        result.Window = window;
        result.Eligible = static_cast<uint32>(weighted.size());
        result.Index = static_cast<int32>(weighted.back().first);
        double target = std::clamp(static_cast<double>(roll), 0.0, 1.0) * total;
        for (auto const& [index, weight] : weighted)
        {
            if (target < weight)
            {
                result.Index = static_cast<int32>(index);
                break;
            }

            target -= weight;
        }

        return result;
    }

    return result;
}

void Matchmaker::OnAddGroup(Player* leader, Group* group, uint8 arenaType, bool rated, uint32 matchmakerRating)
{
    if (!sPlayerbotAIConfig.Ladder.Matchmaker.Enable || !IsRealPlayer(leader))
        return;

    if (!rated && !sPlayerbotAIConfig.Ladder.Matchmaker.Skirmish)
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("Matchmaker::OnAddGroup");
    Incoming incoming;
    incoming.Leader = leader->GetGUID();
    incoming.ArenaType = arenaType;
    incoming.Rated = rated;
    incoming.Mmr = matchmakerRating;
    uint32 size = 1;
    if (group)
    {
        size = group->GetMembersCount();
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            if (IsRealPlayer(ObjectAccessor::FindConnectedPlayer(slot.guid)))
                incoming.RealMembers.push_back(slot.guid);
    }
    else
        incoming.RealMembers.push_back(leader->GetGUID());

    char const* kind = rated ? "rated" : "skirmish";
    if (size < arenaType)
    {
        LOG_INFO("playerbots", "Matchmaker: {} queued {} {}v{} with {} of {} players: not answered", leader->GetName(),
                 kind, arenaType, arenaType, size, arenaType);
        return;
    }

    LOG_INFO("playerbots", "Matchmaker: {} queued {} {}v{} (mmr {})", leader->GetName(), kind, arenaType, arenaType,
             matchmakerRating);
    std::lock_guard<std::mutex> guard(_incomingLock);
    _incoming.push_back(std::move(incoming));
    _hasIncoming.store(true, std::memory_order_relaxed);
}

void Matchmaker::Update(uint32 diff)
{
    bool const world = WorldMatchesOn();
    if (!world && _requests.empty() && _challenges.empty() && !_hasIncoming.load(std::memory_order_relaxed))
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("Matchmaker::Update");
    _checkTimer += diff;
    if (_checkTimer < CheckIntervalMs)
        return;

    uint32 const now = getMSTime();
    _worldTimer += _checkTimer;
    _checkTimer = 0;
    if (world && _worldTimer >= HOUR * IN_MILLISECONDS / sPlayerbotAIConfig.ArenaTeamOptions.WorldMatchesPerHour)
    {
        _worldTimer = 0;
        StartWorldMatch(now);
    }

    TakeIncoming(now);
    std::erase_if(_requests, [this, now](Request& request) { return !Step(request, now); });
    std::erase_if(_challenges, [this, now](Challenge& challenge) { return !StepChallenge(challenge, now); });
}

bool Matchmaker::WorldMatchesOn()
{
    return sPlayerbotAIConfig.ArenaTeamOptions.WorldMatchesPerHour && !sPlayerbotAIConfig.Ladder.Matchmaker.Enable &&
           BotKind::LivingWorld();
}

void Matchmaker::StartWorldMatch(uint32 now)
{
    std::vector<uint8> sizes{ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5};
    PvPDifficultyEntry const* bracket = ArenaBracket(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
    while (bracket && !sizes.empty())
    {
        auto const size = sizes.begin() + urand(0, sizes.size() - 1);
        uint8 const arenaType = *size;
        sizes.erase(size);
        std::vector<MatchmakerCandidate> candidates;
        std::vector<CandidateTeam> teams;
        BuildCandidates(bracket, true, arenaType, candidates, teams, nullptr);
        std::vector<size_t> free;
        for (size_t i = 0; i < candidates.size(); ++i)
            if (!candidates[i].Busy && !candidates[i].Pinned)
                free.push_back(i);

        if (free.size() < 2)
            continue;

        CandidateTeam const& team = teams[free[urand(0, free.size() - 1)]];
        Challenge challenge;
        challenge.TeamId = team.Team->GetId();
        challenge.ArenaType = arenaType;
        challenge.Members = team.Members;
        challenge.SinceMs = now;
        if (!TeamActivity::Instance().Reserve(challenge.TeamId))
            return;

        std::vector<ObjectGuid> const others(team.Members.begin() + 1, team.Members.end());
        PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<ArenaGroupFormationOperation>(
            team.Members.front(), others, static_cast<uint32>(arenaType), challenge.TeamId, team.Team->GetName()));
        LOG_INFO("playerbots", "Matchmaker: world team #{} <{}> looks for a {}v{} match among {}", challenge.TeamId,
                 team.Team->GetName(), arenaType, arenaType, free.size() - 1);
        _challenges.push_back(std::move(challenge));
        return;
    }
}

bool Matchmaker::StepChallenge(Challenge& challenge, uint32 now)
{
    ObjectGuid const captainGuid = challenge.Members.front();
    Player* captain = ObjectAccessor::FindConnectedPlayer(captainGuid);
    if (challenge.Asked)
    {
        if (_hasIncoming.load(std::memory_order_relaxed) ||
            std::any_of(_requests.begin(), _requests.end(),
                        [captainGuid](Request const& request) { return request.Source.Leader == captainGuid; }))
            return true;

        BattlegroundQueueTypeId const queueTypeId = ArenaQueueType(challenge.ArenaType);
        for (ObjectGuid const guid : challenge.Members)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid))
                if (InvitedOrPlaying(member, queueTypeId))
                    return true;

        ReleaseTeam(challenge.TeamId, challenge.Members, true);
        return false;
    }

    ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(challenge.TeamId);
    bool const ready = captain && team && LeadsCompleteArenaTeamGroup(captain, team, challenge.ArenaType);
    if (ready && ArenaJoins::Instance().Join(captain, challenge.ArenaType, true).empty())
    {
        Incoming incoming;
        incoming.Leader = captainGuid;
        incoming.RealMembers.push_back(captainGuid);
        incoming.ArenaType = challenge.ArenaType;
        incoming.Rated = true;
        incoming.Mmr = AverageMmr(team);
        incoming.World = true;
        challenge.Asked = true;
        std::lock_guard<std::mutex> guard(_incomingLock);
        _incoming.push_back(std::move(incoming));
        _hasIncoming.store(true, std::memory_order_relaxed);
        return true;
    }

    if (!ready && captain && team &&
        getMSTimeDiff(challenge.SinceMs, now) < sPlayerbotAIConfig.Ladder.Matchmaker.TimeoutSeconds * IN_MILLISECONDS)
        return true;

    LOG_INFO("playerbots", "Matchmaker: world team #{} gives up: no group or no queue", challenge.TeamId);
    ReleaseTeam(challenge.TeamId, challenge.Members, true);
    return false;
}

void Matchmaker::TakeIncoming(uint32 now)
{
    if (!_hasIncoming.load(std::memory_order_relaxed))
        return;

    std::vector<Incoming> incoming;
    {
        std::lock_guard<std::mutex> guard(_incomingLock);
        incoming.swap(_incoming);
        _hasIncoming.store(false, std::memory_order_relaxed);
    }

    uint32 const minDelay = sPlayerbotAIConfig.Ladder.Matchmaker.DelayMinSeconds;
    uint32 const maxDelay = sPlayerbotAIConfig.Ladder.Matchmaker.DelayMaxSeconds;
    for (Incoming& entry : incoming)
    {
        Request request;
        request.Source = std::move(entry);
        Player* leader = ObjectAccessor::FindConnectedPlayer(request.Source.Leader);
        request.LeaderName = leader ? leader->GetName() : request.Source.Leader.ToString();
        request.QueuedAtMs = now;
        request.PhaseSinceMs = now;
        request.DelayMs = urand(minDelay, maxDelay) * IN_MILLISECONDS;
        // At most one matchmade team per real group: a new queue replaces the earlier answer that has not played
        auto const it =
            std::find_if(_requests.begin(), _requests.end(), [&request](Request const& other)
                         { return other.Source.Leader == request.Source.Leader && other.Current != Phase::Playing; });
        if (it == _requests.end())
        {
            _requests.push_back(std::move(request));
            continue;
        }

        SetOutcome(it->PickSerial, "replaced by a new queue");
        Release(*it, it->Current == Phase::Queued);
        *it = std::move(request);
    }
}

bool Matchmaker::Step(Request& request, uint32 now)
{
    BattlegroundQueueTypeId const queueTypeId = ArenaQueueType(request.Source.ArenaType);
    Player* leader = ObjectAccessor::FindConnectedPlayer(request.Source.Leader);
    bool const playerWaits = leader && WaitsInQueue(leader, queueTypeId);
    bool const playerMatched = leader && InvitedOrPlaying(leader, queueTypeId);
    uint32 const inPhaseMs = getMSTimeDiff(request.PhaseSinceMs, now);
    uint32 const timeoutMs = sPlayerbotAIConfig.Ladder.Matchmaker.TimeoutSeconds * IN_MILLISECONDS;
    Player* captain = request.Captain ? ObjectAccessor::FindConnectedPlayer(request.Captain) : nullptr;

    // The answer failed: the team leaves, the request waits for another pick (the team counts as a recent opponent)
    auto const retry = [this, &request, now](std::string const& reason)
    {
        LOG_INFO("playerbots", "Matchmaker: team #{} withdrawn for {}: {}", request.TeamId, request.LeaderName, reason);
        SetOutcome(request.PickSerial, reason);
        Release(request, true);
        if (request.Picks >= sPlayerbotAIConfig.Ladder.Matchmaker.MaxPicks)
        {
            LOG_INFO("playerbots", "Matchmaker: {} gets no answer after {} picks", request.LeaderName, request.Picks);
            if (!request.Source.World)
                WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Arena, "no_answer", {},
                                         request.Source.ArenaType);

            return false;
        }

        request.Current = Phase::Waiting;
        request.PhaseSinceMs = now;
        request.DelayMs = 0;
        return true;
    };

    switch (request.Current)
    {
        case Phase::Waiting:
            if (!playerWaits)
            {
                LOG_INFO("playerbots", "Matchmaker: {} left the queue before a pick", request.LeaderName);
                if (!request.Source.World)
                    WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Arena, "left",
                                             playerMatched          ? "matched"
                                             : request.Note.empty() ? "early"
                                                                    : "no_team",
                                             getMSTimeDiff(request.QueuedAtMs, now) / IN_MILLISECONDS,
                                             {{"size", static_cast<float>(request.Source.ArenaType)}});

                return false;
            }

            if (inPhaseMs >= request.DelayMs)
                TryPick(request, leader, now);

            return true;
        case Phase::Forming:
        {
            if (!playerWaits)
            {
                LOG_INFO("playerbots", "Matchmaker: {} left the queue; team #{} released", request.LeaderName,
                         request.TeamId);
                SetOutcome(request.PickSerial, "the player left the queue");
                Release(request, false);
                return false;
            }

            ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(request.TeamId);
            if (!captain || !team)
                return retry("the captain or the team is gone");

            if (LeadsCompleteArenaTeamGroup(captain, team, request.Source.ArenaType))
            {
                std::string const error =
                    ArenaJoins::Instance().Join(captain, request.Source.ArenaType, request.Source.Rated);
                if (!error.empty())
                    return retry("the queue refused the team: " + error);

                request.Current = Phase::Queued;
                request.PhaseSinceMs = now;
                SetOutcome(request.PickSerial, "queued");
                LOG_INFO("playerbots", "Matchmaker: team #{} <{}> queued {} for {}", request.TeamId, team->GetName(),
                         request.Source.Rated ? "rated" : "skirmish", request.LeaderName);
                return true;
            }

            if (inPhaseMs >= timeoutMs)
                return retry("its group did not form in time");

            return true;
        }
        case Phase::Queued:
            if (captain && InvitedOrPlaying(captain, queueTypeId))
            {
                uint32 const waited = getMSTimeDiff(request.QueuedAtMs, now) / IN_MILLISECONDS;
                request.Current = Phase::Playing;
                request.PhaseSinceMs = now;
                SetOutcome(request.PickSerial, Acore::StringFormat("match {} s after the player's queue", waited));
                LOG_INFO("playerbots", "Matchmaker: {} meets team #{} {} s after queuing", request.LeaderName,
                         request.TeamId, waited);
                WorldLog::Decision(request.Captain.GetCounter(), WorldLogFormat::DecisionKind::Arena, "meet",
                                   request.Source.World ? "world" : "player", waited,
                                   {{"size", static_cast<float>(request.Source.ArenaType)}}, request.TeamId);
                return true;
            }

            if (playerMatched)
            {
                SetOutcome(request.PickSerial, "the player was paired with another group");
                Release(request, true);
                return false;
            }

            if (!playerWaits)
            {
                LOG_INFO("playerbots", "Matchmaker: {} left the queue; team #{} withdrawn", request.LeaderName,
                         request.TeamId);
                SetOutcome(request.PickSerial, "the player left the queue");
                Release(request, true);
                return false;
            }

            if (!captain || !WaitsInQueue(captain, queueTypeId))
                return retry("the team left the queue");

            if (inPhaseMs >= timeoutMs)
                return retry("no match within the timeout");

            return true;
        case Phase::Playing:
            for (ObjectGuid const& guid : request.Members)
                if (Player* member = ObjectAccessor::FindConnectedPlayer(guid))
                    if (InvitedOrPlaying(member, queueTypeId))
                        return true;

            LOG_INFO("playerbots", "Matchmaker: team #{} is free again (match over)", request.TeamId);
            Release(request, false);
            return false;
    }

    return false;
}

void Matchmaker::TryPick(Request& request, Player* leader, uint32 now)
{
    std::vector<MatchmakerCandidate> candidates;
    std::vector<CandidateTeam> teams;
    BuildCandidates(ArenaBracket(leader->GetLevel()), request.Source.World, request.Source.ArenaType, candidates, teams,
                    nullptr);
    uint32 const waitSeconds = getMSTimeDiff(request.QueuedAtMs, now) / IN_MILLISECONDS;
    MatchmakerPick const pick = Pick(request.Source.Mmr, request.Source.Rated, waitSeconds, candidates,
                                     RecentFor(request), Settings(), frand(0.0f, 1.0f));
    request.PhaseSinceMs = now;
    if (WaitsForLogin(request, leader, candidates, pick, now) || pick.Index < 0)
    {
        std::string const reason = pick.Index < 0 ? "no free team" : "only a distant team is free";
        if (request.Note.empty())
        {
            LOG_INFO("playerbots", "Matchmaker: {} for {} ({} bot teams of {}v{}); retrying", reason,
                     request.LeaderName, candidates.size(), request.Source.ArenaType, request.Source.ArenaType);
            if (!request.Source.World)
                WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Arena, "no_team",
                                         pick.Index < 0 ? "none" : "distant", request.Source.ArenaType);
        }

        request.Note = reason;
        if (request.BroughtTeamId)
            request.Note += Acore::StringFormat("; team #{} logs in", request.BroughtTeamId);

        request.DelayMs = NoCandidateRetryMs;
        return;
    }

    ArenaTeam* team = teams[pick.Index].Team;
    uint32 const teamMmr = candidates[pick.Index].Mmr;
    request.Note.clear();
    ++request.Picks;
    request.TeamId = team->GetId();
    request.Members = teams[pick.Index].Members;
    request.Captain = request.Members.front();
    std::vector<ObjectGuid> const others(request.Members.begin() + 1, request.Members.end());

    TeamActivity::Instance().Reserve(request.TeamId);
    uint32 const keep = sPlayerbotAIConfig.Ladder.Matchmaker.RecentOpponents;
    for (ObjectGuid const& guid : request.Source.RealMembers)
    {
        std::vector<uint32>& recent = _recent[guid];
        recent.push_back(request.TeamId);
        if (recent.size() > keep)
            recent.erase(recent.begin(), recent.end() - keep);
    }

    PickRecord record;
    record.Serial = ++_pickSerial;
    record.At = UnixNow();
    record.Player = request.LeaderName;
    record.TeamId = request.TeamId;
    record.TeamName = team->GetName();
    record.Rated = request.Source.Rated;
    record.PlayerMmr = request.Source.Mmr;
    record.TeamMmr = teamMmr;
    record.Window = pick.Window;
    record.Eligible = pick.Eligible;
    record.WaitSeconds = waitSeconds;
    record.Outcome = "forming its group";
    request.PickSerial = record.Serial;
    _picks.push_front(std::move(record));
    if (_picks.size() > MaxPickRecords)
        _picks.pop_back();

    request.Current = Phase::Forming;
    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<ArenaGroupFormationOperation>(
        request.Captain, others, static_cast<uint32>(request.Source.ArenaType), request.TeamId, team->GetName()));
    LOG_INFO("playerbots",
             "Matchmaker: picked team #{} <{}> for {} ({}, mmr distance {}, window {}, {} eligible, waited {} s)",
             request.TeamId, team->GetName(), request.LeaderName, request.Source.Rated ? "rated" : "skirmish",
             request.Source.Rated ? Distance(request.Source.Mmr, teamMmr) : 0, pick.Window, pick.Eligible, waitSeconds);
    if (!request.Source.World)
        WorldLog::Decision(request.Captain.GetCounter(), WorldLogFormat::DecisionKind::Arena, "answer",
                           candidates[pick.Index].World ? "world" : "ladder", waitSeconds,
                           {{"size", static_cast<float>(request.Source.ArenaType)},
                            {"distance", request.Source.Rated ? Distance(request.Source.Mmr, teamMmr) : 0.0f}},
                           request.TeamId);
}

bool Matchmaker::WaitsForLogin(Request& request, Player* leader, std::vector<MatchmakerCandidate> const& candidates,
                               MatchmakerPick const& pick, uint32 now)
{
    if (pick.Index >= 0 && !pick.Widened)
        return false;

    // Every ladder team is at the level cap: none that logs in could meet a player of another bracket
    if (!leader || ArenaBracket(leader->GetLevel()) != ArenaBracket(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL)))
        return false;

    if (request.BroughtTeamId)
    {
        bool const arrived =
            std::any_of(candidates.begin(), candidates.end(), [&request](MatchmakerCandidate const& candidate)
                        { return candidate.TeamId == request.BroughtTeamId && !candidate.Busy; });
        if (!arrived && getMSTimeDiff(request.BroughtAtMs, now) < BringMaxMs)
            return true;

        // One try for a nearer team; for any team at all, the next one
        if (pick.Index >= 0)
            return false;
    }

    std::vector<uint32> avoid = RecentFor(request);
    if (request.BroughtTeamId)
        avoid.push_back(request.BroughtTeamId);

    uint32 const closerThan =
        pick.Index < 0 ? std::numeric_limits<uint32>::max() : Distance(request.Source.Mmr, candidates[pick.Index].Mmr);
    std::optional<uint32> const rating = request.Source.Rated ? std::optional(request.Source.Mmr) : std::nullopt;
    request.BroughtTeamId = KeptTeams::Instance().Bring(request.Source.ArenaType, rating, closerThan, avoid);
    request.BroughtAtMs = now;
    return request.BroughtTeamId != 0;
}

void Matchmaker::Release(Request& request, bool dequeue)
{
    if (!request.TeamId)
        return;

    ReleaseTeam(request.TeamId, request.Members, dequeue);
    request.TeamId = 0;
    request.Captain.Clear();
    request.Members.clear();
}

void Matchmaker::ReleaseTeam(uint32 teamId, std::vector<ObjectGuid> const& members, bool dequeue)
{
    if (dequeue)
        for (ObjectGuid const& guid : members)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid))
                TeamActivity::LeaveBattlegroundQueues(member, "the matchmaker withdrew its team");

    // Dissolve the group the matchmaker formed, if it still stands as formed; the captain may be offline by now
    Player* captain = ObjectAccessor::FindConnectedPlayer(members.front());
    Group* group = nullptr;
    if (!captain || !captain->InBattleground())
        for (ObjectGuid const& guid : members)
            if (Player* member = ObjectAccessor::FindConnectedPlayer(guid);
                member && !group && !member->InBattleground())
                group = member->GetGroup();

    if (group && group->GetLeaderGUID() == members.front() &&
        std::all_of(group->GetMemberSlots().begin(), group->GetMemberSlots().end(),
                    [&members](Group::MemberSlot const& slot)
                    { return std::find(members.begin(), members.end(), slot.guid) != members.end(); }))
        group->Disband();

    TeamActivity::Instance().Unreserve(teamId);
}

void Matchmaker::SetOutcome(uint32 serial, std::string const& outcome)
{
    for (PickRecord& record : _picks)
    {
        if (record.Serial == serial)
        {
            record.Outcome = outcome;
            return;
        }
    }
}

std::vector<uint32> Matchmaker::RecentFor(Request const& request) const
{
    // The leader's list last: its newest entry is the opponent of the leader's last match
    std::vector<uint32> recent;
    for (ObjectGuid const& guid : request.Source.RealMembers)
        if (guid != request.Source.Leader)
            if (auto const it = _recent.find(guid); it != _recent.end())
                recent.insert(recent.end(), it->second.begin(), it->second.end());

    if (auto const it = _recent.find(request.Source.Leader); it != _recent.end())
        recent.insert(recent.end(), it->second.begin(), it->second.end());

    return recent;
}

MatchmakerSettings Matchmaker::Settings()
{
    MatchmakerSettings settings;
    settings.MmrWidth = sPlayerbotAIConfig.Ladder.Matchmaker.MmrWidth;
    settings.Window = sPlayerbotAIConfig.Ladder.Matchmaker.Window;
    settings.WindowGrowth = sPlayerbotAIConfig.Ladder.Matchmaker.WindowGrowth;
    return settings;
}

char const* Matchmaker::PhaseName(Phase phase)
{
    switch (phase)
    {
        case Phase::Waiting:
            return "waiting";
        case Phase::Forming:
            return "forming";
        case Phase::Queued:
            return "queued";
        case Phase::Playing:
            return "playing";
    }

    return "?";
}

void Matchmaker::BuildCandidates(PvPDifficultyEntry const* bracket, bool ungrouped, uint8 arenaType,
                                 std::vector<MatchmakerCandidate>& candidates, std::vector<CandidateTeam>& teams,
                                 std::vector<std::string>* reasons)
{
    TeamActivity const& activity = TeamActivity::Instance();
    for (auto const& [id, team] : sArenaTeamMgr->GetArenaTeams())
    {
        ArenaTeamPurpose const purpose = BotArenaTeams::Instance().PurposeOf(id);
        if (team->GetType() != arenaType || purpose == ArenaTeamPurpose::None)
            continue;

        MatchmakerCandidate candidate;
        candidate.TeamId = id;
        candidate.World = purpose == ArenaTeamPurpose::World;
        CandidateTeam entry;
        entry.Team = team;
        std::string reason;
        TeamActivity::State const does = activity.StateOf(team, &reason);
        candidate.Pinned = does == TeamActivity::State::Pinned;
        std::string const pinReason = candidate.Pinned ? reason : "";
        if (does == TeamActivity::State::Free || candidate.Pinned)
        {
            reason.clear();
            std::vector<ArenaTeamMember const*> order;
            for (ArenaTeamMember const& member : team->GetMembers())
            {
                if (member.Guid == team->GetCaptain())
                    order.insert(order.begin(), &member);
                else
                    order.push_back(&member);
            }

            uint32 mmrSum = 0;
            for (ArenaTeamMember const* member : order)
            {
                if (entry.Members.size() >= arenaType)
                    break;

                Player* player = ObjectAccessor::FindConnectedPlayer(member->Guid);
                char const* busy =
                    !player || !player->IsInWorld() ? "is offline" : TeamActivity::MemberBusyReason(player);
                if (!busy && bracket && ArenaBracket(player->GetLevel()) != bracket)
                    busy = "is in another level bracket";
                if (!busy && ungrouped && player->GetGroup())
                    busy = "is in a group";

                if (busy)
                {
                    if (reason.empty())
                        reason = Acore::StringFormat("{} {}", member->Name, busy);

                    continue;
                }

                entry.Members.push_back(member->Guid);
                mmrSum += member->MatchMakerRating;
            }

            if (entry.Members.size() >= arenaType)
            {
                reason.clear();
                candidate.Mmr = mmrSum / arenaType;
            }
            else if (reason.empty())
                reason = "too few members";
        }

        if (!reason.empty())
            candidate.Mmr = AverageMmr(team);

        candidate.Busy = !reason.empty();
        if (reasons)
            reasons->push_back(candidate.Busy ? "busy: " + reason : candidate.Pinned ? pinReason : "free");

        candidates.push_back(candidate);
        teams.push_back(std::move(entry));
    }
}

bool Matchmaker::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Matchmaker::HandleStatusCommand");
    Matchmaker& matchmaker = Instance();
    handler->PSendSysMessage(
        "Matchmaker {}: skirmish {}, delay {}-{} s, window {} + {}/s, width {}, {} recent opponents skipped, timeout "
        "{} s, {} picks per queue; {} requests",
        sPlayerbotAIConfig.Ladder.Matchmaker.Enable ? "on" : "off",
        sPlayerbotAIConfig.Ladder.Matchmaker.Skirmish ? "on" : "off",
        sPlayerbotAIConfig.Ladder.Matchmaker.DelayMinSeconds, sPlayerbotAIConfig.Ladder.Matchmaker.DelayMaxSeconds,
        sPlayerbotAIConfig.Ladder.Matchmaker.Window, sPlayerbotAIConfig.Ladder.Matchmaker.WindowGrowth,
        sPlayerbotAIConfig.Ladder.Matchmaker.MmrWidth, sPlayerbotAIConfig.Ladder.Matchmaker.RecentOpponents,
        sPlayerbotAIConfig.Ladder.Matchmaker.TimeoutSeconds, sPlayerbotAIConfig.Ladder.Matchmaker.MaxPicks,
        matchmaker._requests.size());

    uint32 const now = getMSTime();
    for (Request const& request : matchmaker._requests)
        handler->PSendSysMessage("  {} {} {}v{} mmr {}: {} for {} s, queued {} s ago, team {}, {} picks{}",
                                 request.LeaderName, request.Source.Rated ? "rated" : "skirmish",
                                 request.Source.ArenaType, request.Source.ArenaType, request.Source.Mmr,
                                 PhaseName(request.Current), getMSTimeDiff(request.PhaseSinceMs, now) / IN_MILLISECONDS,
                                 getMSTimeDiff(request.QueuedAtMs, now) / IN_MILLISECONDS,
                                 request.TeamId ? Acore::StringFormat("#{}", request.TeamId) : "-", request.Picks,
                                 request.Note.empty() ? "" : " (" + request.Note + ")");

    if (matchmaker._picks.empty())
    {
        handler->SendSysMessage("No picks yet");
        return true;
    }

    uint32 const unixNow = UnixNow();
    std::set<uint32> distinct;
    uint32 ratedPicks = 0;
    uint32 distanceSum = 0;
    uint32 distanceMax = 0;
    handler->SendSysMessage("Last picks, newest first:");
    for (PickRecord const& record : matchmaker._picks)
    {
        uint32 const distance = Distance(record.PlayerMmr, record.TeamMmr);
        distinct.insert(record.TeamId);
        if (record.Rated)
        {
            ++ratedPicks;
            distanceSum += distance;
            distanceMax = std::max(distanceMax, distance);
        }

        handler->PSendSysMessage(
            "  {} s ago: {} vs #{} <{}> {}, mmr {} vs {} (distance {}, window {}, {} eligible, waited {} s): {}",
            unixNow - record.At, record.Player, record.TeamId, record.TeamName, record.Rated ? "rated" : "skirmish",
            record.PlayerMmr, record.TeamMmr, record.Rated ? distance : 0, record.Window, record.Eligible,
            record.WaitSeconds, record.Outcome);
    }

    handler->PSendSysMessage("{} picks listed, {} distinct teams; rated mmr distance mean {}, max {}",
                             matchmaker._picks.size(), distinct.size(), ratedPicks ? distanceSum / ratedPicks : 0,
                             distanceMax);
    return true;
}

bool Matchmaker::HandleCandidatesCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Matchmaker::HandleCandidatesCommand");
    uint8 type = ARENA_TYPE_2v2;
    Optional<uint32> mmr;
    bool valid = true;
    std::istringstream words(args ? args : "");
    for (std::string word; words >> word;)
    {
        if (word == "2v2" || word == "3v3" || word == "5v5")
            type = static_cast<uint8>(word[0] - '0');
        else if (Optional<uint32> const number = Acore::StringTo<uint32>(word))
            mmr = number;
        else
            valid = false;
    }

    if (!valid)
    {
        handler->SendSysMessage("Usage: .playerbots ladder matchmaker candidates [2v2|3v3|5v5] [mmr]");
        handler->SetSentErrorMessage(true);
        return false;
    }

    std::vector<MatchmakerCandidate> candidates;
    std::vector<CandidateTeam> teams;
    std::vector<std::string> reasons;
    BuildCandidates(nullptr, false, type, candidates, teams, &reasons);
    std::vector<size_t> order(candidates.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;

    uint32 const center = mmr.value_or(0);
    std::sort(order.begin(), order.end(), [&candidates, center](size_t a, size_t b)
              { return Distance(candidates[a].Mmr, center) < Distance(candidates[b].Mmr, center); });

    uint32 freeTeams = 0;
    for (size_t i : order)
    {
        MatchmakerCandidate const& candidate = candidates[i];
        if (!candidate.Busy && !candidate.Pinned)
            ++freeTeams;

        handler->PSendSysMessage("  #{} <{}> {}, mmr {}{}: {}", candidate.TeamId, teams[i].Team->GetName(),
                                 candidate.World ? "world" : "ladder", candidate.Mmr,
                                 mmr ? Acore::StringFormat(" (distance {})", Distance(candidate.Mmr, center)) : "",
                                 reasons[i]);
    }

    handler->PSendSysMessage("{} {}v{} teams, {} free (no level bracket check without a player)", candidates.size(),
                             type, type, freeTeams);
    return true;
}

bool Matchmaker::HandleSelftestCommand(ChatHandler* handler, char const* /*args*/)
{
    uint32 checks = 0;
    uint32 failures = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (ok)
            return;

        ++failures;
        handler->PSendSysMessage("MATCHMAKER selftest FAILED: {}", what);
    };

    constexpr uint32 Draws = 1000;
    constexpr uint32 PlayerMmr = 1500;
    MatchmakerSettings settings;
    settings.MmrWidth = 100;
    settings.Window = 200;
    settings.WindowGrowth = 10;
    // Teams 100-109 at MMR 1000-1900 (team 105 at the player's MMR), a busy team at 1500, a pinned one at 1510
    std::vector<MatchmakerCandidate> candidates;
    for (uint32 i = 0; i < 10; ++i)
        candidates.push_back({100 + i, 1000 + i * 100, false, false});

    candidates.push_back({200, 1500, true, false});
    candidates.push_back({201, 1510, false, true});

    // Evenly spread rolls: the counts are the weights' shares
    auto const draw = [&](uint32 mmr, bool rated, uint32 wait, std::vector<uint32> const& recent,
                          std::vector<MatchmakerCandidate> const& pool, uint32& maxDistance)
    {
        std::map<uint32, uint32> counts;
        maxDistance = 0;
        for (uint32 i = 0; i < Draws; ++i)
        {
            MatchmakerPick const pick =
                Pick(mmr, rated, wait, pool, recent, settings, (static_cast<float>(i) + 0.5f) / Draws);
            if (pick.Index < 0)
                continue;

            MatchmakerCandidate const& picked = pool[pick.Index];
            ++counts[picked.TeamId];
            maxDistance = std::max(maxDistance, Distance(mmr, picked.Mmr));
        }

        return counts;
    };

    uint32 maxDistance = 0;
    std::map<uint32, uint32> counts = draw(PlayerMmr, true, 0, {}, candidates, maxDistance);
    check(!counts.contains(200) && !counts.contains(201), "a busy or pinned team was picked");
    check(counts[105] > counts[104] && counts[105] > counts[106], "the nearest team is not the most likely");
    check(counts[104] > counts[103] && counts[106] > counts[107], "the weight does not fall off with the distance");
    check(maxDistance <= 200, Acore::StringFormat("a pick at distance {} outside the window 200", maxDistance));
    check(Pick(PlayerMmr, true, 0, candidates, {}, settings, 0.5f).Window == 200, "window at wait 0 is not 200");
    check(Pick(PlayerMmr, true, 30, candidates, {}, settings, 0.5f).Window == 500, "window at wait 30 s is not 500");
    uint32 maxDistanceLater = 0;
    draw(PlayerMmr, true, 30, {}, candidates, maxDistanceLater);
    check(maxDistanceLater > 200 && maxDistanceLater <= 500,
          Acore::StringFormat("after 30 s the farthest pick is at {} (want 201-500)", maxDistanceLater));
    handler->PSendSysMessage(
        "MATCHMAKER selftest weights, mmr {} wait 0: #103 {} #104 {} #105 {} #106 {} #107 {}; "
        "wait 30 s: farthest pick at distance {}",
        PlayerMmr, counts[103], counts[104], counts[105], counts[106], counts[107], maxDistanceLater);

    // An empty window doubles until it holds a team: 200 -> 1600 reaches 1400-1900 from 3000
    MatchmakerPick const distant = Pick(3000, true, 0, candidates, {}, settings, 0.5f);
    check(distant.Index >= 0 && distant.Window == 1600 && distant.Eligible == 6,
          Acore::StringFormat("distant player: index {} window {} eligible {}", distant.Index, distant.Window,
                              distant.Eligible));

    counts = draw(PlayerMmr, true, 0, {105, 104, 106}, candidates, maxDistance);
    check(!counts.contains(104) && !counts.contains(105) && !counts.contains(106) && counts.size() == 2,
          "a recent opponent was picked");

    // Only recent teams free: every one but the newest may be drawn
    std::vector<MatchmakerCandidate> const recentOnly = {
        {1, 1500, false, false}, {2, 1500, false, false}, {3, 1500, false, false}, {4, 1500, true, false}};
    counts = draw(PlayerMmr, true, 0, {1, 2, 3}, recentOnly, maxDistance);
    check(!counts.contains(3) && !counts.contains(4) && counts[1] > 0 && counts[2] > 0,
          "with only recent teams free the newest was picked, or none");

    std::vector<MatchmakerCandidate> busyOnly = candidates;
    for (MatchmakerCandidate& candidate : busyOnly)
        candidate.Busy = true;

    check(Pick(PlayerMmr, true, 600, busyOnly, {}, settings, 0.5f).Index < 0, "a pick among busy teams only");

    // A team of the world only while no ladder team is free, and a far one counts as such
    std::vector<MatchmakerCandidate> mixed = {{1, 2500, false, false}, {2, 1500, false, false, true}};
    MatchmakerPick const ladderFirst = Pick(PlayerMmr, true, 0, mixed, {}, settings, 0.5f);
    check(ladderFirst.Index == 0 && ladderFirst.Widened, "a world team was picked before a free ladder team");
    mixed[0].Busy = true;
    MatchmakerPick const world = Pick(PlayerMmr, true, 0, mixed, {}, settings, 0.5f);
    check(world.Index == 1 && !world.Widened, "no world team was picked with every ladder team busy");

    // Skirmish: no MMR weight, every free team equally likely
    counts = draw(0, false, 0, {}, candidates, maxDistance);
    bool even = counts.size() == 10;
    for (auto const& [teamId, count] : counts)
        even = even && count >= 90 && count <= 110;

    check(even, "skirmish picks are not uniform over the free teams");

    // Variety: picks in a row with the last 3 opponents skipped, random rolls (fixed seed)
    uint32 seed = 12345;
    auto const roll = [&seed]()
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };

    std::vector<uint32> recent;
    std::map<uint32, uint32> variety;
    uint32 repeats = 0;
    uint32 distanceSum = 0;
    for (uint32 i = 0; i < Draws; ++i)
    {
        MatchmakerPick const pick = Pick(PlayerMmr, true, 0, candidates, recent, settings, roll());
        if (pick.Index < 0)
            continue;

        uint32 const teamId = candidates[pick.Index].TeamId;
        if (!recent.empty() && recent.back() == teamId)
            ++repeats;

        ++variety[teamId];
        distanceSum += Distance(PlayerMmr, candidates[pick.Index].Mmr);
        recent.push_back(teamId);
        if (recent.size() > 3)
            recent.erase(recent.begin());
    }

    uint32 most = 0;
    std::string listing;
    for (auto const& [teamId, count] : variety)
    {
        most = std::max(most, count);
        listing += Acore::StringFormat(" #{} (mmr {}): {}", teamId, 1000 + (teamId - 100) * 100, count);
    }

    check(repeats == 0, Acore::StringFormat("{} picks repeated the previous opponent", repeats));
    check(variety.size() >= 5 && most <= Draws / 2,
          Acore::StringFormat("{} distinct opponents, the most frequent {} times", variety.size(), most));
    handler->PSendSysMessage(
        "MATCHMAKER selftest variety, {} picks in a row (mmr {}, 3 recent skipped, mean distance "
        "{}):{}",
        Draws, PlayerMmr, distanceSum / Draws, listing);
    handler->PSendSysMessage("MATCHMAKER selftest: {} checks, {} failed", checks, failures);
    return true;
}

// Records a real player's group queue; the matchmaker's own teams pass through the filter (bot leaders)
class MatchmakerBattlegroundScript : public AllBattlegroundScript
{
public:
    MatchmakerBattlegroundScript()
        : AllBattlegroundScript("MatchmakerBattlegroundScript", {ALLBATTLEGROUNDHOOK_ON_ADD_GROUP})
    {
    }

    void OnAddGroup(BattlegroundQueue* /*queue*/, GroupQueueInfo* /*ginfo*/, uint32& /*index*/, Player* leader,
                    Group* group, BattlegroundTypeId /*bgTypeId*/, PvPDifficultyEntry const* /*bracketEntry*/,
                    uint8 arenaType, bool isRated, bool /*isPremade*/, uint32 /*arenaRating*/, uint32 matchmakerRating,
                    uint32 /*arenaTeamId*/, uint32 /*opponentsArenaTeamId*/) override
    {
        Matchmaker::Instance().OnAddGroup(leader, group, arenaType, isRated, matchmakerRating);
    }
};

void AddSC_matchmaker() { new MatchmakerBattlegroundScript(); }
