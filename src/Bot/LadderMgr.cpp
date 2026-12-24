/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LadderMgr.h"

#include <algorithm>
#include <array>

#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BotArenaTeams.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "LadderConfig.h"
#include "LadderTeams.h"
#include "LoadoutGrantRules.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "Timer.h"

namespace
{
constexpr uint32 CheckIntervalMs = 1000;
constexpr uint32 DefaultGmPinMinutes = 60;
constexpr uint32 MaxGmPinMinutes = 7 * 24 * 60;

uint32 UnixNow() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

Optional<uint32> ParseTeamId(char const* args)
{
    if (!args || !*args)
        return {};

    std::string_view text(args);
    text = text.substr(0, text.find(' '));
    return Acore::StringTo<uint32>(text);
}

bool Refuse(ChatHandler* handler, std::string const& message)
{
    handler->PSendSysMessage("{}", message);
    handler->SetSentErrorMessage(true);
    return false;
}

}  // namespace

namespace
{
char const* RoleName(uint32 role)
{
    switch (role)
    {
        case LADDER_ROLE_MAIN:
            return "main";
        case LADDER_ROLE_ARENA:
            return "arena";
        default:
            return "off";
    }
}

constexpr char const* MovesOffText =
    "Ladder moves are off (needs Playerbots.Ladder.Role = 1 or 2, and CharacterDatabase.WorkerThreads and "
    "PlayerbotsDatabase.WorkerThreads = 1)";

// The save barrier of a departure is a query queued behind the writes: it proves them done only while one worker runs
// a database's queue in order. The pools read their settings once, at the start.
bool OneWorkerPerDatabase()
{
    static bool const one = sConfigMgr->GetOption<uint8>("CharacterDatabase.WorkerThreads", 1) == 1 &&
                            sConfigMgr->GetOption<uint8>("PlayerbotsDatabase.WorkerThreads", 1) == 1;
    return one;
}
}  // namespace

bool LadderMgr::MovesOn() { return sPlayerbotAIConfig.Ladder.Role != LADDER_ROLE_OFF && OneWorkerPerDatabase(); }

void LadderMgr::LoadRoster()
{
    // Runs in OnBeforeWorldInitialized, before the world thread is known to the thread checks; a config reload keeps
    // the first load
    uint32 const role = sPlayerbotAIConfig.Ladder.Role;
    if (role == LADDER_ROLE_OFF || _rosterLoaded)
        return;

    if (!MovesOn())
        LOG_ERROR("server.loading", "{}", MovesOffText);

    _rosterLoaded = true;
    _hostedOnly = role == LADDER_ROLE_ARENA;
    uint32 const start = getMSTime();
    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_LADDER_ROSTER_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const guid = fields[0].Get<uint32>();
            uint32 const teamId = fields[1].Get<uint32>();
            if (fields[2].Get<uint8>() == ROSTER_AWAY)
            {
                _away.insert(guid);
                _awayTeams.insert(teamId);
            }
            else if (_hostedOnly)
            {
                _hosted.insert(guid);
                _hostedTeams.insert(teamId);
            }
        } while (result->NextRow());
    }

    // Main keeps its own teams but the away ones; an arena instance keeps only the hosted ones
    std::vector<ArenaTeam*> dropped;
    for (auto const& [id, team] : sArenaTeamMgr->GetArenaTeams())
        if (_hostedOnly ? !_hostedTeams.contains(id) : _awayTeams.contains(id))
            dropped.push_back(team);

    for (ArenaTeam* team : dropped)
        DropTeam(team);

    for (uint32 const teamId : _awayTeams)
    {
        Move& move = _moves[teamId];
        move.Current = State::Departed;  // not busy, so no SetState
        move.Note = "away (roster)";
    }

    uint32 missing = 0;
    for (uint32 const teamId : _hostedTeams)
        if (!sArenaTeamMgr->GetArenaTeamById(teamId))
            ++missing;

    LOG_INFO("server.loading",
             ">> Ladder role {}: roster hosts {} bots in {} teams, {} bots in {} teams away; {} teams dropped from "
             "memory in {} ms",
             RoleName(role), _hosted.size(), _hostedTeams.size(), _away.size(), _awayTeams.size(), dropped.size(),
             GetMSTimeDiffToNow(start));
    if (_hostedOnly && _hosted.empty())
        LOG_WARN("server.loading",
                 "Playerbots.Ladder.Role = 2 and the ladder roster hosts no bot: no random bot logs in");

    if (missing)
        LOG_WARN("server.loading", "Ladder roster: {} hosted teams have no arena_team row", missing);
}

void LadderMgr::LoginHosted()
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::LoginHosted");
    for (uint32 const low : _hosted)
        sRandomPlayerbotMgr.LadderLogin(low);
}

// No DB write; the caller saves first where the team changed in memory
void LadderMgr::DropTeam(ArenaTeam* team)
{
    uint32 const teamId = team->GetId();
    uint8 const slot = team->GetSlot();
    sArenaTeamMgr->RemoveArenaTeam(teamId);
    for (ArenaTeamMember const& member : team->GetMembers())
        if (sCharacterCache->GetCharacterArenaTeamIdByGuid(member.Guid, slot) == teamId)
            sCharacterCache->UpdateCharacterArenaTeamId(member.Guid, slot, 0);

    delete team;
}

bool LadderMgr::IsBusy(State state)
{
    return state == State::Departing || state == State::Saving || state == State::Arriving;
}

char const* LadderMgr::StateName(State state)
{
    switch (state)
    {
        case State::Departing:
            return "departing";
        case State::Saving:
            return "departing (saving)";
        case State::Departed:
            return "departed";
        case State::Arriving:
            return "arriving";
        case State::Hosted:
            return "hosted";
        case State::Failed:
            return "failed";
    }

    return "unknown";
}

void LadderMgr::SetState(Move& move, State state)
{
    bool const wasBusy = IsBusy(move.Current);
    bool const isBusy = IsBusy(state);
    move.Current = state;
    if (isBusy && !wasBusy)
        ++_busy;
    else if (wasBusy && !isBusy && _busy)
        --_busy;
}

// Lets the members of a move log in again through the random bot manager (arena role: hosts them)
void LadderMgr::ReleaseMembers(uint32 teamId, Move& move)
{
    for (ObjectGuid const& guid : move.Members)
    {
        uint32 const low = guid.GetCounter();
        bool released = _away.erase(low) > 0;
        if (_hostedOnly && _hosted.insert(low).second)
            released = true;

        if (released)
            sRandomPlayerbotMgr.LadderLogin(low);
    }

    _awayTeams.erase(teamId);
    if (_hostedOnly)
        _hostedTeams.insert(teamId);

    move.Members.clear();
    move.LoggedOut = false;
}

// The team is still in memory: its members come back and the roster says hosted again
void LadderMgr::CancelDepart(uint32 teamId, Move& move, State state, std::string const& note)
{
    if (!move.Members.empty())
        WriteRoster(teamId, move.Members, false);

    ReleaseMembers(teamId, move);
    TeamActivity::Instance().EndMove(teamId);
    SetState(move, state);
    move.Note = note;
}

// Async playerbots DB writes; nothing with role 0, whose away set lives in memory only
void LadderMgr::WriteRoster(uint32 teamId, std::vector<ObjectGuid> const& members, bool away)
{
    if (!_rosterLoaded)
        return;

    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();
    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_LADDER_ROSTER_TEAM);
    stmt->SetData(0, teamId);
    trans->Append(stmt);
    // Main: no row means hosted
    if (away || _hostedOnly)
    {
        for (ObjectGuid const& guid : members)
        {
            stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_LADDER_ROSTER);
            stmt->SetData(0, guid.GetCounter());
            stmt->SetData(1, teamId);
            stmt->SetData(2, static_cast<uint8>(away ? ROSTER_AWAY : ROSTER_HOSTED));
            trans->Append(stmt);
        }
    }

    PlayerbotsDatabase.CommitTransaction(trans);
}

void LadderMgr::Fail(uint32 teamId, std::string const& reason)
{
    Move& move = _moves[teamId];
    SetState(move, State::Failed);
    TeamActivity::Instance().EndMove(teamId);
    move.Note = reason;
    LOG_WARN("playerbots", "Ladder: arena team {} failed: {}", teamId, reason);
}

void LadderMgr::Update(uint32 diff)
{
    if (!_busy)
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::Update");
    _queryProcessor.ProcessReadyCallbacks();

    _checkTimer += diff;
    if (_checkTimer < CheckIntervalMs)
        return;

    uint32 const elapsed = _checkTimer;
    _checkTimer = 0;
    uint32 const timeoutMs = sPlayerbotAIConfig.Ladder.DepartTimeoutSeconds * IN_MILLISECONDS;
    for (auto& [teamId, move] : _moves)
    {
        if (move.Current != State::Departing)
            continue;

        move.WaitedMs += elapsed;
        if (move.WaitedMs >= timeoutMs)
        {
            // E.g. a member held online by a player's bot manager never leaves ObjectAccessor
            std::string const note =
                Acore::StringFormat("depart cancelled after {} s ({})", move.WaitedMs / IN_MILLISECONDS, move.Note);
            CancelDepart(teamId, move, State::Failed, note);
            LOG_WARN("playerbots", "Ladder: arena team {} failed: {}", teamId, note);
            continue;
        }

        UpdateDeparting(teamId, move);
    }
}

void LadderMgr::UpdateDeparting(uint32 teamId, Move& move)
{
    ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teamId);
    if (!team)
    {
        CancelDepart(teamId, move, State::Failed, "the team left memory while departing");
        LOG_WARN("playerbots", "Ladder: arena team {} failed: {}", teamId, move.Note);
        return;
    }

    // Also once the logouts have started: a contact noted for an offline member, a GM pin
    std::string reason;
    if (TeamActivity::Instance().IsPinned(team, &reason))
    {
        CancelDepart(teamId, move, State::Failed, Acore::StringFormat("depart cancelled: pinned ({})", reason));
        LOG_INFO("playerbots", "Ladder: arena team {} failed: {}", teamId, move.Note);
        return;
    }

    // A member who joined after the logouts started (recruit) restarts the wait
    if (move.LoggedOut)
    {
        for (ArenaTeamMember const& member : team->GetMembers())
        {
            if (std::find(move.Members.begin(), move.Members.end(), member.Guid) == move.Members.end())
            {
                move.LoggedOut = false;
                break;
            }
        }
    }

    if (!move.LoggedOut)
    {
        // Only an invite or a match holds the team: a logout with a pending rated invite counts a loss
        // (BattlegroundQueue::RemovePlayer) and writes a deserter row (WorldSession::LogoutPlayer)
        for (ArenaTeamMember const& member : team->GetMembers())
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid);
            if (player && (player->InBattleground() || TeamActivity::HasBattlegroundInvite(player)))
            {
                move.Note = Acore::StringFormat("waits: {} is invited to or in a battleground", member.Name);
                return;
            }
        }

        // A member merely queued leaves its queues now, so no invite reaches it before its logout lands, and a team
        // without an opponent on this server does not wait forever. It does not queue again while the team departs
        // (TeamActivity::IsQueueBlocked)
        for (ArenaTeamMember const& member : team->GetMembers())
        {
            if (Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid))
                TeamActivity::LeaveBattlegroundQueues(player, "its team departs");
        }

        for (ArenaTeamMember const& member : team->GetMembers())
        {
            uint32 const low = member.Guid.GetCounter();
            if (std::find(move.Members.begin(), move.Members.end(), member.Guid) == move.Members.end())
                move.Members.push_back(member.Guid);

            _away.insert(low);
            if (_hostedOnly)
                _hosted.erase(low);

            sRandomPlayerbotMgr.LadderLogout(low);
        }

        _awayTeams.insert(teamId);
        _hostedTeams.erase(teamId);
        WriteRoster(teamId, move.Members, true);
        move.LoggedOut = true;
        move.Note = "waits for the logouts";
        LOG_INFO("playerbots", "Ladder: arena team {} <{}> logs out {} members", teamId, team->GetName(),
                 team->GetMembersSize());
        return;
    }

    // A member whose login was in flight leaves a moment later (AbandonPendingLogin)
    if (std::any_of(move.Members.begin(), move.Members.end(),
                    [](ObjectGuid const& guid) { return ObjectAccessor::FindConnectedPlayer(guid) != nullptr; }))
        return;

    // Every member is offline and saved (their logout saves are queued before the barrier below)
    team->SaveToDB(true);
    std::string const name = team->GetName();
    uint32 const rating = team->GetRating();
    DropTeam(team);
    SetState(move, State::Saving);
    move.Note = Acore::StringFormat("<{}> rating {} dropped; waits for the save barrier", name, rating);

    // One async worker per DB (OneWorkerPerDatabase): FIFO, so each answer
    // follows every write queued before it; the playerbots DB one covers the loadout store's rows (a grant)
    _queryProcessor.AddCallback(
        CharacterDatabase.AsyncQuery("SELECT 1")
            .WithChainingCallback([](QueryCallback& callback, QueryResult /*result*/)
                                  { callback.SetNextQuery(PlayerbotsDatabase.AsyncQuery("SELECT 1")); })
            .WithCallback(
                [this, teamId, name](QueryResult /*result*/)
                {
                    auto const it = _moves.find(teamId);
                    if (it == _moves.end() || it->second.Current != State::Saving)
                        return;

                    SetState(it->second, State::Departed);
                    it->second.Note =
                        Acore::StringFormat("<{}> saved and dropped, {} members away", name, it->second.Members.size());
                    LOG_INFO("playerbots", "Ladder: arena team {} <{}> departed", teamId, name);
                }));
}

void LadderMgr::OnTeamRow(QueryCallback& callback, uint32 teamId, QueryResult result)
{
    if (!result)
    {
        Fail(teamId, "no arena_team row");
        return;
    }

    // Checked before the loader runs: LoadMembersFromDB deletes the row of a member without a characters row
    Field* fields = result->Fetch();
    uint64 const members = fields[15].Get<uint64>();
    uint64 const named = fields[16].Get<uint64>();
    uint64 const captain = fields[17].Get<uint64>();
    if (!members)
    {
        Fail(teamId, "no arena_team_member rows");
        return;
    }

    if (named != members)
    {
        Fail(teamId, Acore::StringFormat("{} of {} members have no characters row", members - named, members));
        return;
    }

    if (!captain)
    {
        Fail(teamId, "the captain is no member");
        return;
    }

    _teamRows[teamId] = result;
    callback.SetNextQuery(CharacterDatabase.AsyncQuery(Acore::StringFormat(
        "SELECT atm.arenaTeamId, atm.guid, atm.weekGames, atm.weekWins, atm.seasonGames, atm.seasonWins, c.name, "
        "class, personalRating, matchMakerRating, maxMMR FROM arena_team_member atm"
        " INNER JOIN arena_team ate USING (arenaTeamId)"
        " LEFT JOIN characters AS c ON atm.guid = c.guid"
        " LEFT JOIN character_arena_stats AS cas ON c.guid = cas.guid AND (cas.slot = 0 AND ate.type = 2 OR "
        "cas.slot = 1 AND ate.type = 3 OR cas.slot = 2 AND ate.type = 5)"
        " WHERE atm.arenaTeamId = {}",
        teamId)));
}

void LadderMgr::OnMemberRows(uint32 teamId, QueryResult result)
{
    QueryResult teamRow;
    if (auto const it = _teamRows.find(teamId); it != _teamRows.end())
    {
        teamRow = it->second;
        _teamRows.erase(it);
    }

    if (!teamRow || !result)
    {
        Fail(teamId, "no member rows");
        return;
    }

    if (ArenaTeam* stale = sArenaTeamMgr->GetArenaTeamById(teamId))
    {
        for (ArenaTeamMember const& member : stale->GetMembers())
        {
            if (ObjectAccessor::FindConnectedPlayer(member.Guid))
            {
                Fail(teamId, Acore::StringFormat("the loaded team's member {} is online", member.Name));
                return;
            }
        }

        sArenaTeamMgr->RemoveArenaTeam(teamId);
        delete stale;
    }

    ArenaTeam* team = new ArenaTeam;
    if (!team->LoadArenaTeamFromDB(teamRow) || !team->LoadMembersFromDB(result))
    {
        delete team;
        Fail(teamId, "the loader refused the rows (no captain among the members?)");
        return;
    }

    sArenaTeamMgr->AddArenaTeam(team);
    // Read and restored: the manager has no getter for the next id
    uint32 const next = sArenaTeamMgr->GenerateArenaTeamId();
    sArenaTeamMgr->SetNextArenaTeamId(std::max(next, teamId + 1));

    // Every loaded member is hosted here now, also when main restarted while the team was away
    Move& move = _moves[teamId];
    for (ArenaTeamMember const& member : team->GetMembers())
        if (std::find(move.Members.begin(), move.Members.end(), member.Guid) == move.Members.end())
            move.Members.push_back(member.Guid);

    // Loadouts WLO8: no loadout rows move with a team; a member's login on a test server grants its PvP set
    FinishArrive(teamId, team);
}

void LadderMgr::FinishArrive(uint32 teamId, ArenaTeam* team)
{
    Move& move = _moves[teamId];
    WriteRoster(teamId, move.Members, false);
    ReleaseMembers(teamId, move);
    TeamActivity::Instance().EndMove(teamId);
    if (BotArenaTeams& store = BotArenaTeams::Instance(); store.PurposeOf(teamId) == ArenaTeamPurpose::None)
        store.SetPurpose(team, ArenaTeamPurpose::Ladder);

    SetState(move, State::Hosted);
    move.HostedSince = UnixNow();
    move.Note = Acore::StringFormat("<{}> rating {}, {} members loaded", team->GetName(), team->GetRating(),
                                    team->GetMembersSize());
    LOG_INFO("playerbots", "Ladder: arena team {} arrived: {}", teamId, move.Note);
}

bool LadderMgr::HandleDepartCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleDepartCommand");
    if (!MovesOn())
        return Refuse(handler, MovesOffText);

    Optional<uint32> const teamId = ParseTeamId(args);
    if (!teamId)
        return Refuse(handler, "Usage: .playerbots ladder depart <arenaTeamId>");

    LadderMgr& mgr = Instance();
    if (auto const it = mgr._moves.find(*teamId); it != mgr._moves.end() && IsBusy(it->second.Current))
        return Refuse(handler, Acore::StringFormat("Team {} is {}", *teamId, StateName(it->second.Current)));

    ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(*teamId);
    if (!team)
        return Refuse(handler, Acore::StringFormat("Team {} is not loaded", *teamId));

    for (ArenaTeamMember const& member : team->GetMembers())
    {
        // IsRandomBot is false for an offline bot (not in currentBots): test the account
        if (!sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(member.Guid)))
            return Refuse(handler, Acore::StringFormat("Team {}: {} is no random bot", *teamId, member.Name));

        // The roster has one row per bot, and the away set one team per bot
        for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
        {
            uint32 const otherTeamId = sCharacterCache->GetCharacterArenaTeamIdByGuid(member.Guid, slot);
            if (slot != team->GetSlot() && otherTeamId)
                return Refuse(handler, Acore::StringFormat("Team {}: {} is also in arena team {}", *teamId, member.Name,
                                                           otherTeamId));
        }
    }

    std::string reason;
    if (!TeamActivity::Instance().MayTake(team, TeamActivity::Use::Depart, &reason) ||
        !TeamActivity::Instance().StartMove(*teamId))
        return Refuse(handler, Acore::StringFormat("Team {}: {}", *teamId, reason));

    Move& move = mgr._moves[*teamId];
    mgr.ReleaseMembers(*teamId, move);
    move.WaitedMs = 0;
    move.Note = "waits until no member is invited to or in a battleground";
    mgr.SetState(move, State::Departing);
    handler->PSendSysMessage("Team {} <{}> rating {} departing: {}", *teamId, team->GetName(), team->GetRating(),
                             move.Note);
    LOG_INFO("playerbots", "Ladder: arena team {} <{}> departing", *teamId, team->GetName());
    return true;
}

bool LadderMgr::HandleArriveCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleArriveCommand");
    if (!MovesOn())
        return Refuse(handler, MovesOffText);

    Optional<uint32> const teamId = ParseTeamId(args);
    if (!teamId)
        return Refuse(handler, "Usage: .playerbots ladder arrive <arenaTeamId>");

    LadderMgr& mgr = Instance();
    if (auto const it = mgr._moves.find(*teamId); it != mgr._moves.end() && IsBusy(it->second.Current))
    {
        Move& move = it->second;
        if (move.Current != State::Departing)
            return Refuse(handler,
                          Acore::StringFormat("Team {} is {}: {}", *teamId, StateName(move.Current), move.Note));

        // Still in memory, also once the logouts have started: the arrive cancels the depart
        mgr.CancelDepart(*teamId, move, State::Hosted, "depart cancelled");
        handler->PSendSysMessage("Team {}: depart cancelled", *teamId);
        LOG_INFO("playerbots", "Ladder: arena team {}: depart cancelled", *teamId);
        return true;
    }

    if (ArenaTeam* loaded = sArenaTeamMgr->GetArenaTeamById(*teamId))
        for (ArenaTeamMember const& member : loaded->GetMembers())
            if (ObjectAccessor::FindConnectedPlayer(member.Guid))
                return Refuse(handler, Acore::StringFormat("Team {} is loaded and {} is online", *teamId, member.Name));

    if (!TeamActivity::Instance().StartMove(*teamId))
        return Refuse(handler, Acore::StringFormat("Team {} is held by the matchmaker", *teamId));

    Move& move = mgr._moves[*teamId];
    move.WaitedMs = 0;
    move.Note = "loading the rows";
    mgr.SetState(move, State::Arriving);

    // The startup loader's queries (ArenaTeamMgr::LoadArenaTeams) filtered by the team, plus the member checks
    uint32 const id = *teamId;
    std::string const teamSql = Acore::StringFormat(
        "SELECT ate.arenaTeamId, ate.name, ate.captainGuid, ate.type, ate.backgroundColor, ate.emblemStyle, "
        "ate.emblemColor, ate.borderStyle, ate.borderColor, ate.rating, ate.weekGames, ate.weekWins, ate.seasonGames, "
        "ate.seasonWins, ate.`rank`, "
        "(SELECT COUNT(*) FROM arena_team_member m WHERE m.arenaTeamId = ate.arenaTeamId), "
        "(SELECT COUNT(*) FROM arena_team_member m INNER JOIN characters c ON c.guid = m.guid "
        "WHERE m.arenaTeamId = ate.arenaTeamId AND c.name <> ''), "
        "(SELECT COUNT(*) FROM arena_team_member m WHERE m.arenaTeamId = ate.arenaTeamId AND m.guid = ate.captainGuid) "
        "FROM arena_team ate WHERE ate.arenaTeamId = {}",
        id);
    mgr._queryProcessor.AddCallback(
        CharacterDatabase.AsyncQuery(teamSql)
            .WithChainingCallback([&mgr, id](QueryCallback& callback, QueryResult result)
                                  { mgr.OnTeamRow(callback, id, result); })
            .WithCallback([&mgr, id](QueryResult result) { mgr.OnMemberRows(id, result); }));
    handler->PSendSysMessage("Team {} arriving: loading its rows", id);
    LOG_INFO("playerbots", "Ladder: arena team {} arriving", id);
    return true;
}

bool LadderMgr::HandleStatusCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleStatusCommand");
    LadderMgr const& mgr = Instance();
    Optional<uint32> const teamId = ParseTeamId(args);
    std::string const& serverId = sPlayerbotAIConfig.Ladder.ServerId;
    handler->PSendSysMessage("Ladder role {} (server {}); moves {}; {} pending; queues {}; random bots online {} of {}",
                             RoleName(sPlayerbotAIConfig.Ladder.Role), serverId.empty() ? "unnamed" : serverId,
                             MovesOn() ? "on" : "off", mgr._busy,
                             TeamActivity::Instance().IsDraining() ? "drained" : "open",
                             sRandomPlayerbotMgr.GetPlayerbotsCount(), sRandomPlayerbotMgr.GetMaxAllowedBotCount());

    uint32 arenas = 0;
    uint32 rated = 0;
    for (Battleground const* bg : sBattlegroundMgr->GetActiveBattlegrounds())
    {
        if (!bg->isArena())
            continue;

        ++arenas;
        if (bg->isRated())
            ++rated;
    }

    std::string const hosted = mgr._hostedOnly ? Acore::StringFormat("roster hosts {} teams ({} bots); ",
                                                                     mgr._hostedTeams.size(), mgr._hosted.size())
                                               : "";
    handler->PSendSysMessage("Arena teams in memory {}; {}away {} teams ({} members); arenas running {} ({} rated)",
                             sArenaTeamMgr->GetArenaTeams().size(), hosted, mgr._awayTeams.size(), mgr._away.size(),
                             arenas, rated);
    if (LadderTeams::IsOn())
        handler->PSendSysMessage("Ladder teams: {}", LadderTeams::CountsText());

    std::array<uint32, static_cast<size_t>(State::Failed) + 1> counts{};
    for (auto const& [id, move] : mgr._moves)
        ++counts[static_cast<size_t>(move.Current)];

    handler->PSendSysMessage("Moves: {} departing, {} saving, {} departed, {} arriving, {} hosted, {} failed",
                             counts[static_cast<size_t>(State::Departing)], counts[static_cast<size_t>(State::Saving)],
                             counts[static_cast<size_t>(State::Departed)], counts[static_cast<size_t>(State::Arriving)],
                             counts[static_cast<size_t>(State::Hosted)], counts[static_cast<size_t>(State::Failed)]);
    uint32 shown = 0;
    for (auto const& [id, move] : mgr._moves)
    {
        if (teamId && id != *teamId)
            continue;

        handler->PSendSysMessage("#{} {}: {} ({} s)", id, StateName(move.Current), move.Note, move.WaitedMs / 1000);
        ++shown;
    }

    ArenaTeam* team = teamId ? sArenaTeamMgr->GetArenaTeamById(*teamId) : nullptr;
    if (teamId && !shown)
        handler->PSendSysMessage("#{} {}", *teamId, team ? "hosted" : "not loaded");

    if (team)
    {
        std::string reason;
        TeamActivity::Instance().StateOf(team, &reason);
        handler->PSendSysMessage("#{} {}", *teamId, reason);
    }

    return true;
}

bool LadderMgr::HandleTeamsCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleTeamsCommand");
    std::string_view const filter = args ? std::string_view(args) : std::string_view();
    bool const onlyPinned = filter == "pinned";
    bool const onlyBusy = filter == "busy";
    if (!filter.empty() && !onlyPinned && !onlyBusy)
        return Refuse(handler, "Usage: .playerbots ladder teams [pinned|busy]");

    LadderMgr const& mgr = Instance();
    TeamActivity& activity = TeamActivity::Instance();
    uint32 const now = UnixNow();
    uint32 const start = static_cast<uint32>(GameTime::GetStartTime().count());
    uint32 busyTeams = 0;
    uint32 pinnedTeams = 0;
    for (auto const& [id, team] : sArenaTeamMgr->GetArenaTeams())
    {
        std::string reason;
        bool const pinned = activity.IsPinned(team, &reason);
        TeamActivity::State const does = activity.StateOf(team);
        bool const busy = does != TeamActivity::State::Free && does != TeamActivity::State::Pinned;
        if (pinned)
            ++pinnedTeams;

        if (busy)
            ++busyTeams;

        if ((onlyPinned && !pinned) || (onlyBusy && !busy))
            continue;

        uint32 online = 0;
        uint32 mmr = 0;
        for (ArenaTeamMember const& member : team->GetMembers())
        {
            mmr += member.MatchMakerRating;
            if (ObjectAccessor::FindConnectedPlayer(member.Guid))
                ++online;
        }

        uint32 const members = team->GetMembersSize();
        auto const it = mgr._moves.find(id);
        bool const moved = it != mgr._moves.end();
        uint32 const since = moved && it->second.HostedSince ? it->second.HostedSince : start;
        std::string const state =
            moved && IsBusy(it->second.Current) ? Acore::StringFormat(" {}", StateName(it->second.Current)) : "";
        handler->PSendSysMessage("#{} <{}> {}v{} rating {} mmr {} members {}/{} hosted {} min{}{}{}", id,
                                 team->GetName(), team->GetType(), team->GetType(), team->GetRating(),
                                 members ? mmr / members : 0, online, members, (now - since) / MINUTE, state,
                                 busy ? " busy" : "", pinned ? " pinned (" + reason + ")" : "");
    }

    handler->PSendSysMessage("{} teams in memory: {} busy, {} pinned; {} recent contacts; queues {}",
                             sArenaTeamMgr->GetArenaTeams().size(), busyTeams, pinnedTeams, activity.ContactCount(),
                             TeamActivity::Instance().IsDraining() ? "drained" : "open");
    return true;
}

bool LadderMgr::HandlePinCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandlePinCommand");
    if (!MovesOn())
        return Refuse(handler, MovesOffText);

    std::string_view const text = args ? std::string_view(args) : std::string_view();
    size_t const space = text.find(' ');
    Optional<uint32> const teamId = ParseTeamId(args);
    Optional<uint32> const minutes = space == std::string_view::npos ? Optional<uint32>(DefaultGmPinMinutes)
                                                                     : Acore::StringTo<uint32>(text.substr(space + 1));
    if (!teamId || !minutes || *minutes > MaxGmPinMinutes)
        return Refuse(handler, "Usage: .playerbots ladder pin <arenaTeamId> [minutes, default 60; 0 unpins]");

    TeamActivity::Instance().Pin(*teamId, *minutes ? UnixNow() + *minutes * MINUTE : 0);
    if (!*minutes)
    {
        handler->PSendSysMessage("Team {}: GM pin removed", *teamId);
        return true;
    }

    handler->PSendSysMessage(
        "Team {} pinned for {} min; a depart still waiting for its members is cancelled (one that is saving completes)",
        *teamId, *minutes);
    LOG_INFO("playerbots", "Ladder: arena team {} pinned by a GM for {} min", *teamId, *minutes);
    return true;
}

bool LadderMgr::HandleDrainCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleDrainCommand");
    if (!MovesOn())
        return Refuse(handler, MovesOffText);

    TeamActivity::Instance().SetDraining(true);
    handler->SendSysMessage("Ladder drained: no arena team member queues; queued members and matches carry on");
    LOG_INFO("playerbots", "Ladder: drained");
    return true;
}

bool LadderMgr::HandleUndrainCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderMgr::HandleUndrainCommand");
    if (!MovesOn())
        return Refuse(handler, MovesOffText);

    TeamActivity::Instance().SetDraining(false);
    handler->SendSysMessage("Ladder undrained: arena team members queue again");
    LOG_INFO("playerbots", "Ladder: undrained");
    return true;
}
