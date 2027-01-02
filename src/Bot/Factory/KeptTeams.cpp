/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "KeptTeams.h"

#include <algorithm>
#include <array>
#include <utility>

#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "BotArenaTeams.h"
#include "CharacterCache.h"
#include "GameTime.h"
#include "LadderConfig.h"
#include "LadderMgr.h"
#include "LadderTeams.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldLog.h"

namespace
{
constexpr uint32 CheckIntervalMs = 10 * IN_MILLISECONDS;
// One world log row a size and ten minutes
constexpr uint32 ChecksPerRow = 60;
// How long a team stays; random, so that not all go at once
constexpr uint32 KeepMinSeconds = 1 * HOUR;
constexpr uint32 KeepMaxSeconds = 3 * HOUR;
// A team logged in for a player's queue
constexpr uint32 BringSeconds = 15 * MINUTE;

std::array<uint8, 3> constexpr Types{ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5};

// The share of the bot cap that kept teams take, and with those that log in for a player
constexpr uint32 KeptCapDivisor = 3;
constexpr uint32 BroughtCapDivisor = 2;

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

uint32 AverageMmr(ArenaTeam* team)
{
    uint32 sum = 0;
    for (ArenaTeamMember const& member : team->GetMembers())
        sum += member.MatchMakerRating;

    return team->GetMembersSize() ? sum / team->GetMembersSize() : 0;
}

// An offline member could log in and play at the level cap
bool MayComeOnline(ObjectGuid guid)
{
    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
    return entry && entry->Level >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) &&
           !LadderMgr::Instance().IsAway(guid.GetCounter()) &&
           !(sPlayerbotAIConfig.DisableDeathKnightLogin && entry->Class == CLASS_DEATH_KNIGHT);
}
}  // namespace

// Main with ladder teams, once the first bots are in: with DisabledWithoutRealPlayer none are while nobody plays
bool KeptTeams::IsReady()
{
    return LadderTeams::IsOn() && sRandomPlayerbotMgr.GetPlayerBotsBegin() != sRandomPlayerbotMgr.GetPlayerBotsEnd();
}

std::vector<KeptTeamRules::Team> KeptTeams::TeamsOf(uint8 type) const
{
    std::vector<KeptTeamRules::Team> teams;
    for (ArenaTeam* arenaTeam : BotArenaTeams::Instance().InMemory(type, ArenaTeamPurpose::Ladder))
    {
        KeptTeamRules::Team team;
        team.Id = arenaTeam->GetId();
        team.Rating = AverageMmr(arenaTeam);
        team.Size = type;
        team.Tie = rand32();
        if (auto const it = _kept.find(team.Id); it != _kept.end())
        {
            team.KeptUntil = it->second.Until;
            team.Brought = it->second.Brought;
        }

        team.Free = arenaTeam->GetMembersSize() >= type &&
                    TeamActivity::Instance().StateOf(arenaTeam) == TeamActivity::State::Free;
        for (ArenaTeamMember const& member : arenaTeam->GetMembers())
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid);
            if (player && player->IsInWorld())
            {
                ++team.Online;
                team.Free = team.Free && player->GetLevel() >= sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) &&
                            !TeamActivity::MemberBusyReason(player);
            }
            else
                team.Free = team.Free && MayComeOnline(member.Guid);
        }

        teams.push_back(team);
    }

    return teams;
}

void KeptTeams::Login(ArenaTeam* team)
{
    for (ArenaTeamMember const& member : team->GetMembers())
        if (!ObjectAccessor::FindConnectedPlayer(member.Guid) && MayComeOnline(member.Guid))
            sRandomPlayerbotMgr.LadderLogin(member.Guid.GetCounter(), true);
}

void KeptTeams::RebuildMembers()
{
    _members.clear();
    std::unordered_set<uint32> teams;
    for (auto it = _kept.begin(); it != _kept.end();)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(it->first);
        if (!team)
        {
            it = _kept.erase(it);
            continue;
        }

        for (ArenaTeamMember const& member : team->GetMembers())
            _members.insert(member.Guid.GetCounter());

        teams.insert(it->first);
        ++it;
    }

    TeamActivity::Instance().SetKept(std::move(teams));
}

void KeptTeams::Check(uint8 type, uint32 now)
{
    uint32 const wanted =
        std::min(sPlayerbotAIConfig.Ladder.KeptTeams, BotArenaTeams::Wanted(type, ArenaTeamPurpose::Ladder));
    std::vector<KeptTeamRules::Team> const teams = TeamsOf(type);
    std::size_t otherBots = _members.size();
    for (KeptTeamRules::Team const& team : teams)
        otherBots -= team.KeptUntil ? std::min<std::size_t>(otherBots, team.Size) : 0;

    std::vector<std::size_t> const chosen =
        KeptTeamRules::Within(teams, KeptTeamRules::Choose(teams, wanted, now), otherBots,
                              sRandomPlayerbotMgr.GetMaxAllowedBotCount() / KeptCapDivisor, now);
    std::unordered_map<uint32, Keep> kept;
    for (std::size_t const index : chosen)
    {
        KeptTeamRules::Team const& team = teams[index];
        bool const starts = !team.KeptUntil;
        kept[team.Id] = {starts ? now + urand(KeepMinSeconds, KeepMaxSeconds) : team.KeptUntil, team.Brought};
        if (team.Online >= team.Size)
            continue;

        if (ArenaTeam* arenaTeam = sArenaTeamMgr->GetArenaTeamById(team.Id))
        {
            if (starts)
                LOG_DEBUG("playerbots", "Kept teams: #{} <{}> ({}v{}, {}) logs in, {} of {} were online", team.Id,
                          arenaTeam->GetName(), type, type, team.Rating, team.Online, team.Size);

            Login(arenaTeam);
        }
    }

    SizeCount& count = _counts[type];
    count.Whole = std::count_if(teams.begin(), teams.end(), [](auto const& team) { return team.IsWhole(); });
    count.Kept = kept.size();
    ++count.Checks;
    count.Short += count.Whole < wanted;
    if (count.Checks % ChecksPerRow == 0)
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Arena, "kept",
                                 type == ARENA_TYPE_2v2   ? "2v2"
                                 : type == ARENA_TYPE_3v3 ? "3v3"
                                                          : "5v5",
                                 count.Whole,
                                 {{"kept", static_cast<float>(count.Kept)}, {"wanted", static_cast<float>(wanted)}});

    for (KeptTeamRules::Team const& team : teams)
        _kept.erase(team.Id);

    _kept.merge(kept);
    RebuildMembers();
}

void KeptTeams::Update(uint32 diff)
{
    _timer += diff;
    if (_timer < CheckIntervalMs)
        return;

    _timer = 0;
    if (!IsReady())
    {
        _kept.clear();
        RebuildMembers();
        return;
    }

    PLAYERBOT_CHECK_WORLD_THREAD("KeptTeams::Update");
    // A drained ladder counts every online member as busy: choosing now would log in one team after the other
    if (TeamActivity::Instance().IsDraining())
        return;

    uint32 const now = Now();
    for (uint8 const type : Types)
        Check(type, now);
}

uint32 KeptTeams::Bring(uint8 type, std::optional<uint32> rating, uint32 closerThan, std::vector<uint32> const& avoid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("KeptTeams::Bring");
    if (!IsReady() || TeamActivity::Instance().IsDraining() ||
        _members.size() + type > sRandomPlayerbotMgr.GetMaxAllowedBotCount() / BroughtCapDivisor)
        return 0;

    std::vector<KeptTeamRules::Team> const teams = TeamsOf(type);
    std::size_t const index = KeptTeamRules::NearestOffline(teams, rating, avoid);
    if (index >= teams.size() || (rating && KeptTeamRules::Distance(teams[index], *rating) >= closerThan))
        return 0;

    ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teams[index].Id);
    if (!team)
        return 0;

    Keep& keep = _kept[team->GetId()];
    keep = {std::max(keep.Until, Now() + BringSeconds), true};
    Login(team);
    RebuildMembers();
    LOG_INFO("playerbots", "Kept teams: #{} <{}> ({}v{}, {}) logs in for a player's queue{}", team->GetId(),
             team->GetName(), type, type, teams[index].Rating, rating ? Acore::StringFormat(" at {}", *rating) : "");
    return team->GetId();
}

std::string KeptTeams::StatusText() const
{
    std::string text;
    for (uint8 const type : Types)
    {
        auto const it = _counts.find(type);
        SizeCount const count = it != _counts.end() ? it->second : SizeCount();
        text +=
            Acore::StringFormat("{}{}v{} {} kept, {} whole and free, {} of {} checks short", text.empty() ? "" : "; ",
                                type, type, count.Kept, count.Whole, count.Short, count.Checks);
    }

    return text;
}
