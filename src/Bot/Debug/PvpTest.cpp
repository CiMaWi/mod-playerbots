/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTest.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <ctime>
#include <limits>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "AiFactory.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "BattlegroundRV.h"
#include "BotProfileMgr.h"
#include "BotTactics.h"
#include "CcTacticStrategy.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "EventLog.h"
#include "Group.h"
#include "GroupMgr.h"
#include "LabCopies.h"
#include "LadderMgr.h"
#include "Log.h"
#include "MatchLog.h"
#include "NaturalTrace.h"
#include "NaturalTraceConfig.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestConfig.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "SidePlan.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tactics.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "Transport.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using namespace PvpTestUtil;

namespace
{
constexpr uint32 AcceptFallbackMs = 15000;         // bots that have not entered by then get the accept packet sent
constexpr uint16 BattlefieldPortUnknown = 0x1F90;  // the constant the client sends, as in BGStatusAction
constexpr uint8 BattlefieldPortAccept = 1;
constexpr uint32 MaxPlanConcurrency = 4;  // matches of one plan at once
constexpr uint32 MaxPlanTotal = 10000;
constexpr size_t RecentOutcomeCount = 3;  // outcomes shown by "plan status"

struct ArenaMap
{
    char const* Key;
    BattlegroundTypeId Type;
};

std::array<ArenaMap, 5> const ArenaMaps = {{
    {"na", BATTLEGROUND_NA},
    {"be", BATTLEGROUND_BE},
    {"rl", BATTLEGROUND_RL},
    {"ds", BATTLEGROUND_DS},
    {"rv", BATTLEGROUND_RV},
}};

// loadouts WLO3b: the battlegrounds the harness forces (map=ws|ab, test only; never drawn by map=random). The match goes
// by the arena's recipe, with the battleground's own template and queue and no arena type.
struct ForcedGround
{
    char const* Key;
    BattlegroundTypeId Type;
    size_t Roster;  // of a full side
};

constexpr std::array<ForcedGround, 3> ForcedGrounds = {
    {{"ws", BATTLEGROUND_WS, 10}, {"ab", BATTLEGROUND_AB, 15}, {"ey", BATTLEGROUND_EY, 15}}};

bool IsForcedGround(BattlegroundTypeId type)
{
    return std::any_of(ForcedGrounds.begin(), ForcedGrounds.end(),
                       [type](ForcedGround const& ground) { return ground.Type == type; });
}

ForcedGround const* FindForcedGround(std::string const& key)
{
    auto const itr = std::find_if(ForcedGrounds.begin(), ForcedGrounds.end(),
                                  [&key](ForcedGround const& ground) { return key == ground.Key; });
    return itr == ForcedGrounds.end() ? nullptr : &*itr;
}

constexpr char const* PlanUsage =
    "Usage: .playerbots pvptest plan start total=<n> [concurrency=<n>] [seed=<base>] [map=na|be|rl|ds|rv|random] "
    "[pool=random|teams:<teamA>;<teamB>;...|bots:<name>,<name>,...|comps:<class>/<spec>+<class>/<spec>[;...]] "
    "[skill=<hi>:<lo>] [tacticsA=<+name,-name>] [tacticsB=<+name,-name>] [trace=0|1] (quote a token that "
    "contains spaces; tactics edits start from the empty mask, an empty value means no tactic)";

constexpr char const* Usage =
    "Usage: .playerbots pvptest arena <teamA|name,name[,..]> <teamB|name,name[,..]> (a roster of 2, 3 or 5 names, a "
    "full side in a battleground, sets the size, a team plays 2v2) [map=na|be|rl|ds|rv|ws|ab|ey|random] (ws, ab, ey: "
    "Warsong "
    "Gulch, Arathi Basin, Eye of the Storm) [rated=0|1] "
    "[seed=<n>] [skillA=<1-99>] [skillB=<1-99>] [tacticsA=<+name,-name>] [tacticsB=<+name,-name>] [trace=0|1] "
    "[planA=off|<rule>:<n>,..] [planB=..] (battlegrounds: the side plays without the side plan, or with other numbers) "
    "[copyA=<template>] [copyB=<template>] (quote team names with spaces; tactics edits start from the empty mask, "
    "an empty value means no tactic; copyX: the side plays as lab copies of the template, which gives the skill)";

std::string DescribeSide(PvpTestSide const& side)
{
    std::string names;
    for (std::string const& name : side.Names)
        names += names.empty() ? name : ", " + name;

    return Acore::StringFormat("{} [{}]", side.Label, names);
}

bool ResolveSide(std::string const& spec, uint8 arenaType, PvpTestSide& side, std::string& error)
{
    side = PvpTestSide();
    side.Label = spec;
    if (spec.find(',') == std::string::npos)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamByName(spec, arenaType);
        if (!team)
        {
            error = Acore::StringFormat("No {}v{} arena team named '{}' (a roster is name,name)", arenaType, arenaType,
                                        spec);
            return false;
        }

        side.Label = team->GetName();
        side.ArenaTeamId = team->GetId();
        for (ArenaTeamMember const& member : team->GetMembers())
            side.Members.push_back(member.Guid);
    }
    else
    {
        std::stringstream stream(spec);
        std::string name;
        while (std::getline(stream, name, ','))
        {
            name = Trim(name);
            if (name.empty())
                continue;

            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (guid.IsEmpty())
            {
                error = Acore::StringFormat("No character named '{}'", name);
                return false;
            }

            side.Members.push_back(guid);
        }
    }

    if (side.Members.size() != arenaType)
    {
        error = Acore::StringFormat("Side '{}' has {} members, a {}v{} match needs {}", side.Label, side.Members.size(),
                                    arenaType, arenaType, arenaType);
        return false;
    }

    uint32 const requiredLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    for (ObjectGuid const& guid : side.Members)
    {
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
        if (!entry)
        {
            error = Acore::StringFormat("Character {} of side '{}' is unknown", guid.ToString(), side.Label);
            return false;
        }

        if (!sPlayerbotAIConfig.IsInRandomAccountList(entry->AccountId))
        {
            error = Acore::StringFormat("{} is not a random bot", entry->Name);
            return false;
        }

        if (entry->Level != requiredLevel)
        {
            error = Acore::StringFormat("{} is level {}, the match needs level {}", entry->Name, entry->Level,
                                        requiredLevel);
            return false;
        }

        side.Names.push_back(entry->Name);
    }

    side.LoginRequested.assign(side.Members.size(), false);
    return true;
}

// Fills in the map: a named arena, or one drawn from the seed among the arenas this server has
bool ChooseMap(std::string const& key, PvpTestArenaParams& params, std::string& error)
{
    if (ForcedGround const* const ground = FindForcedGround(key))
    {
        if (!sBattlegroundMgr->GetBattlegroundTemplate(ground->Type))
        {
            error = Acore::StringFormat("Battleground '{}' is not available on this server", key);
            return false;
        }

        params.Map = ground->Type;
        return true;
    }

    if (key != "random")
    {
        auto const itr =
            std::find_if(ArenaMaps.begin(), ArenaMaps.end(), [&key](ArenaMap const& map) { return key == map.Key; });
        if (itr == ArenaMaps.end())
        {
            error = Acore::StringFormat("Unknown map '{}' (na, be, rl, ds, rv, ws, ab, random)", key);
            return false;
        }

        if (!sBattlegroundMgr->GetBattlegroundTemplate(itr->Type))
        {
            error = Acore::StringFormat("Arena '{}' is not available on this server", key);
            return false;
        }

        params.Map = itr->Type;
        return true;
    }

    std::vector<BattlegroundTypeId> available;
    for (ArenaMap const& map : ArenaMaps)
    {
        if (sBattlegroundMgr->GetBattlegroundTemplate(map.Type))
            available.push_back(map.Type);
    }

    if (available.empty())
    {
        error = "No arena is available on this server";
        return false;
    }

    std::mt19937 generator(params.Seed);
    params.Map = available[generator() % available.size()];
    return true;
}

// G6b: the harness's running arenas, read on the arena's map thread at its end
std::mutex HarnessArenasLock;
std::unordered_set<uint32> HarnessArenas;
}  // namespace

void PvpTestMgr::MarkHarnessArena(uint32 instanceId, bool harness)
{
    if (!instanceId)
        return;

    std::lock_guard<std::mutex> guard(HarnessArenasLock);
    if (harness)
        HarnessArenas.insert(instanceId);
    else
        HarnessArenas.erase(instanceId);
}

bool PvpTestMgr::TakeHarnessArena(uint32 instanceId)
{
    std::lock_guard<std::mutex> guard(HarnessArenasLock);
    return HarnessArenas.erase(instanceId) != 0;
}

PvpTestArenaJob::~PvpTestArenaJob() { PvpTestMgr::MarkHarnessArena(_instanceId, false); }

PvpTestArenaJob::PvpTestArenaJob(PvpTestArenaParams const& params, PvpTestSide sideA, PvpTestSide sideB,
                                 ObjectGuid issuer)
    : _params(params), _sideA(std::move(sideA)), _sideB(std::move(sideB)), _issuer(issuer)
{
    // The record has every field from the start, so a failed or stopped match is still a complete line
    _record.Id = _params.MatchId;
    MatchLog::Stamp(_record);  // M9: server and match id (the id stays the harness id)
    _record.PlanId = _params.PlanId;
    _record.Index = _params.PlanIndex;
    _record.StartTime = PvpTestRecordWriter::IsoTimeNow();
    _record.Seed = _params.Seed;
    _record.ArenaType = _params.ArenaType;
    _record.Rated = _params.Rated;
    if (Battleground* bgTemplate = sBattlegroundMgr->GetBattlegroundTemplate(_params.Map))
        _record.Map = bgTemplate->GetName();

    for (size_t index = 0; index < _record.Sides.size(); ++index)
    {
        PvpTestSide const& side = index == 0 ? _sideA : _sideB;
        PvpTestSideRecord& sideRecord = _record.Sides[index];
        sideRecord.Label = side.Label;
        sideRecord.Side = index == 0 ? 'A' : 'B';
        sideRecord.TeamId = side.ArenaTeamId;
        sideRecord.Faction = index == 0 ? "alliance" : "horde";
        sideRecord.ForcedComp = index == 0 ? _params.CompA : _params.CompB;
        if (uint8 const forcedSkill = index == 0 ? _params.SkillA : _params.SkillB)
            sideRecord.ForcedSkill = forcedSkill;

        std::optional<std::string> const& forcedTactics = index == 0 ? _params.TacticsA : _params.TacticsB;
        uint32 forcedMask = 0;
        std::string tacticsError;
        if (forcedTactics && ApplyTacticMaskEdit(0, *forcedTactics, forcedMask, tacticsError))
        {
            sideRecord.ForcedTactics = *forcedTactics;
            sideRecord.ForcedTacticMask = forcedMask;
        }

        for (size_t member = 0; member < side.Members.size(); ++member)
        {
            PvpTestBotRecord bot;
            bot.Guid = side.Members[member].GetCounter();
            bot.Name = side.Names[member];
            if (CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(side.Members[member]))
            {
                bot.ClassId = entry->Class;
                bot.RaceId = entry->Race;
                bot.Level = entry->Level;
            }

            sideRecord.Bots.push_back(std::move(bot));
        }
    }

    EnterStage(Stage::Gather);
}

char const* PvpTestArenaJob::StageName(Stage stage)
{
    switch (stage)
    {
        case Stage::Resolve:
            return "resolve";
        case Stage::Gather:
            return "gather";
        case Stage::Start:
            return "start";
        case Stage::Monitor:
            return "monitor";
        case Stage::TearDown:
            return "tear-down";
        case Stage::Done:
            return "done";
    }

    return "unknown";
}

bool PvpTestArenaJob::Resolve(PvpTestArenaParams const& params, PvpTestSide& sideA, PvpTestSide& sideB,
                              std::string& error)
{
    if (!ResolveSide(params.SideA, params.ArenaType, sideA, error) ||
        !ResolveSide(params.SideB, params.ArenaType, sideB, error))
        return false;

    std::set<ObjectGuid> distinct(sideA.Members.begin(), sideA.Members.end());
    distinct.insert(sideB.Members.begin(), sideB.Members.end());
    if (distinct.size() != sideA.Members.size() + sideB.Members.size())
    {
        error = "A bot is listed twice (the sides must not overlap)";
        return false;
    }

    if (params.Rated && (!sideA.ArenaTeamId || !sideB.ArenaTeamId))
    {
        error = "rated=1 needs two arena teams, not name rosters";
        return false;
    }

    return true;
}

std::vector<ObjectGuid> PvpTestArenaJob::AllMembers() const
{
    std::vector<ObjectGuid> members(_sideA.Members);
    members.insert(members.end(), _sideB.Members.begin(), _sideB.Members.end());
    return members;
}

void PvpTestArenaJob::EnterStage(Stage stage)
{
    _stage = stage;
    _stageMs = 0;
    LOG_INFO("playerbots", "PVPTEST arena {} vs {}: stage {}", _sideA.Label, _sideB.Label, StageName(stage));
}

void PvpTestArenaJob::Fail(std::string const& reason)
{
    _result.Outcome = "failed";
    _result.FailedStage = StageName(_stage);
    _result.Reason = reason;
    EnterStage(Stage::TearDown);
}

void PvpTestArenaJob::Abort(std::string const& reason)
{
    if (_stage == Stage::Done || _stage == Stage::TearDown)
        return;

    // The scores die with the arena, so a stopped fight keeps what was counted so far
    if (_stage == Stage::Monitor)
    {
        if (Battleground* arena = sBattlegroundMgr->GetBattleground(_instanceId, _bgTypeId))
            CaptureScores(arena);

        _result.FightMs = _fightStarted ? _totalMs - _fightStartMs : 0;
    }

    _result.Outcome = "stopped";
    _result.FailedStage = StageName(_stage);
    _result.Reason = reason;
    EnterStage(Stage::TearDown);
}

void PvpTestArenaJob::Update(uint32 diff)
{
    if (_stage == Stage::Done)
        return;

    _stageMs += diff;
    _totalMs += diff;
    _tickMs += diff;
    bool const slowTick = _tickMs >= TickIntervalMs;
    if (slowTick)
        _tickMs = 0;

    switch (_stage)
    {
        case Stage::Gather:
            if (slowTick)
                UpdateGather();
            break;
        case Stage::Monitor:
            UpdateMonitor(slowTick);
            break;
        case Stage::TearDown:
            if (slowTick)
                UpdateTearDown();
            break;
        default:
            break;
    }
}

bool PvpTestArenaJob::GatherMember(PvpTestSide& side, size_t index)
{
    ObjectGuid const guid = side.Members[index];
    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    if (!player)
    {
        if (!side.LoginRequested[index])
        {
            // Asynchronous: the bot appears on a later tick
            side.LoginRequested[index] = true;
            sRandomPlayerbotMgr.AddPlayerBot(guid, 0);
        }

        return false;
    }

    if (!player->IsInWorld() || player->IsBeingTeleported())
        return false;

    // A bot in the world before its AI is made (a cold login) is not ready yet: the gather's deadline names it if the AI
    // never comes (CF20b: whole pairs failed at once here)
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return false;

    if (botAI->HasGameClientMaster())
    {
        Fail(Acore::StringFormat("{} is with a real player", side.Names[index]));
        return false;
    }

    if (player->InBattleground())
    {
        player->LeaveBattleground();
        return false;
    }

    if (player->InBattlegroundQueue())
    {
        LeaveQueues(player);
        return false;
    }

    if (!player->IsAlive())
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
        return false;
    }

    return !player->IsInCombat();
}

void PvpTestArenaJob::UpdateGather()
{
    std::vector<std::string> waiting;
    for (PvpTestSide* side : {&_sideA, &_sideB})
    {
        for (size_t index = 0; index < side->Members.size(); ++index)
        {
            if (!GatherMember(*side, index))
                waiting.push_back(side->Names[index]);

            if (_stage != Stage::Gather)
                return;  // a member failed the job
        }
    }

    if (!GatherTemplates(waiting))
        return;  // a template failed the job

    if (!waiting.empty())
    {
        if (_stageMs >= GatherTimeoutMs)
        {
            std::string names;
            for (std::string const& name : waiting)
                names += names.empty() ? name : ", " + name;

            Fail(Acore::StringFormat("not ready after {} s: {}", GatherTimeoutMs / MsPerSecond, names));
        }

        return;
    }

    // G0j-b: the copies are pinned while every bot is out of the arena (talents change only outside)
    if (!_copiesApplied && (_params.CopyA || _params.CopyB))
    {
        std::string error;
        if (!ApplyCopies(error))
        {
            Fail(error);
            return;
        }
    }

    // Groups and the arena in the same tick, so the bots' AI cannot leave the new groups in between
    EnterStage(Stage::Start);
    if (!FormGroup(_sideA) || !FormGroup(_sideB))
    {
        Fail("could not form the groups");
        return;
    }

    std::string error;
    if (!StartArena(error))
    {
        Fail(error);
        return;
    }

    EnterStage(Stage::Monitor);
}

bool PvpTestArenaJob::FormGroup(PvpTestSide& side)
{
    std::vector<Player*> players;
    for (ObjectGuid const& guid : side.Members)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player)
            return false;

        if (Group* group = player->GetGroup())
            group->RemoveMember(guid);

        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            botAI->Reset();

        players.push_back(player);
    }

    Group* group = new Group();
    if (!group->Create(players.front()))
    {
        delete group;
        return false;
    }

    if (players.size() > MAXGROUPSIZE)
        group->ConvertToRaid();
    sGroupMgr->AddGroup(group);
    side.GroupId = group->GetGUID().GetCounter();
    for (size_t index = 1; index < players.size(); ++index)
    {
        if (!group->AddMember(players[index]))
            return false;
    }

    return group->GetMembersCount() == side.Members.size();
}

// The forced-match recipe of BattlegroundQueue::BattlegroundQueueUpdate (rated arenas) and the group join of
// WorldSession::HandleBattlemasterJoinArena, without the queue wait
bool PvpTestArenaJob::StartArena(std::string& error)
{
    // WLO3b: a battleground queues and invites the groups for the battleground itself, with no arena type
    bool const battleground = IsForcedGround(_params.Map);
    BattlegroundTypeId const queueBgTypeId = battleground ? _params.Map : BATTLEGROUND_AA;
    uint8 const arenaType = battleground ? 0 : _params.ArenaType;
    Battleground* bgTemplate = sBattlegroundMgr->GetBattlegroundTemplate(queueBgTypeId);
    Group* groupA = sGroupMgr->GetGroupByGUID(_sideA.GroupId);
    Group* groupB = sGroupMgr->GetGroupByGUID(_sideB.GroupId);
    Player* leaderA = ObjectAccessor::FindConnectedPlayer(_sideA.Members.front());
    Player* leaderB = ObjectAccessor::FindConnectedPlayer(_sideB.Members.front());
    if (!bgTemplate || !groupA || !groupB || !leaderA || !leaderB)
    {
        error = "the arena template, a group or a leader is missing";
        return false;
    }

    PvPDifficultyEntry const* bracketEntry = GetBattlegroundBracketByLevel(bgTemplate->GetMapId(), leaderA->GetLevel());
    if (!bracketEntry)
    {
        error = Acore::StringFormat("no arena bracket for level {}", leaderA->GetLevel());
        return false;
    }

    _queueTypeId = BattlegroundMgr::BGQueueTypeId(queueBgTypeId, arenaType);
    BattlegroundQueue& queue = sBattlegroundMgr->GetBattlegroundQueue(_queueTypeId);
    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player)
        {
            error = Acore::StringFormat("{} went offline", guid.ToString());
            return false;
        }

        PvPDifficultyEntry const* entry = GetBattlegroundBracketByLevel(bgTemplate->GetMapId(), player->GetLevel());
        if (!entry || entry->GetBracketId() != bracketEntry->GetBracketId())
        {
            error = Acore::StringFormat("{} is in another level bracket", player->GetName());
            return false;
        }

        // AddGroup asserts that no member is queued already
        GroupQueueInfo queued;
        if (queue.GetPlayerGroupInfoData(guid, &queued))
        {
            error = Acore::StringFormat("{} is still in the arena queue", player->GetName());
            return false;
        }
    }

    uint32 ratingA = 0;
    uint32 ratingB = 0;
    uint32 matchmakerRatingA = 0;
    uint32 matchmakerRatingB = 0;
    if (_params.Rated)
    {
        ArenaTeam* teamA = sArenaTeamMgr->GetArenaTeamById(_sideA.ArenaTeamId);
        ArenaTeam* teamB = sArenaTeamMgr->GetArenaTeamById(_sideB.ArenaTeamId);
        if (!teamA || !teamB)
        {
            error = "an arena team is gone";
            return false;
        }

        ratingA = teamA->GetRating();
        ratingB = teamB->GetRating();
        matchmakerRatingA = teamA->GetAverageMMR(groupA);
        matchmakerRatingB = teamB->GetAverageMMR(groupB);
    }

    GroupQueueInfo* infoA = queue.AddGroup(leaderA, groupA, queueBgTypeId, bracketEntry, arenaType, _params.Rated,
                                           false, ratingA, matchmakerRatingA, _params.Rated ? _sideA.ArenaTeamId : 0);
    GroupQueueInfo* infoB = queue.AddGroup(leaderB, groupB, queueBgTypeId, bracketEntry, arenaType, _params.Rated,
                                           false, ratingB, matchmakerRatingB, _params.Rated ? _sideB.ArenaTeamId : 0);
    infoA->OpponentsTeamRating = ratingB;
    infoA->OpponentsMatchmakerRating = matchmakerRatingB;
    infoB->OpponentsTeamRating = ratingA;
    infoB->OpponentsMatchmakerRating = matchmakerRatingA;
    for (ObjectGuid const& guid : AllMembers())
    {
        if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
            player->AddBattlegroundQueueId(_queueTypeId);
    }

    // The tear-down takes the queued players out again when this fails
    Battleground* arena = sBattlegroundMgr->CreateNewBattleground(_params.Map, bracketEntry, arenaType, _params.Rated);
    if (!arena)
    {
        error = "could not create the arena";
        return false;
    }

    if ((_params.PlanA && !SidePlans::Order(arena, TEAM_ALLIANCE, *_params.PlanA)) ||
        (_params.PlanB && !SidePlans::Order(arena, TEAM_HORDE, *_params.PlanB)))
    {
        error = "planA / planB names an unknown rule";
        return false;
    }

    // M9: the match log leaves the record of this arena to this job (it hands over the ratings at the arena's end)
    MatchLog::Claim(arena->GetInstanceID(), _record.MatchId);
    // The invite decides the sides, so two teams of one faction can meet
    arena->SetArenaMatchmakerRating(TEAM_ALLIANCE, matchmakerRatingA);
    arena->SetArenaMatchmakerRating(TEAM_HORDE, matchmakerRatingB);
    queue.InviteGroupToBG(infoA, arena, TEAM_ALLIANCE);
    queue.InviteGroupToBG(infoB, arena, TEAM_HORDE);
    arena->StartBattleground();

    _instanceId = arena->GetInstanceID();
    PvpTestMgr::MarkHarnessArena(_instanceId, true);
    _bgTypeId = arena->GetBgTypeID();
    _result.Map = arena->GetName();
    _record.Map = _result.Map;
    CaptureRoster();
    LOG_INFO("playerbots", "PVPTEST arena {} vs {}: {} instance {} created, rated {}, seed {}", DescribeSide(_sideA),
             DescribeSide(_sideB), _result.Map, _instanceId, _params.Rated ? 1 : 0, _params.Seed);
    return true;
}

namespace
{
// CF.335: a side's tactic set as the test constraint row tactics (on with a set, off with 0), taken on the bot's map
// thread at its next update
void PostTacticsRow(PlayerbotAI* botAI, uint32 tactics)
{
    TravelOrder order;
    order.on = tactics ? TestConstraints::TACTICS : 0;
    order.off = tactics ? 0 : TestConstraints::TACTICS;
    order.tactics = tactics;
    order.postedMs = getMSTime();
    TravelOrders::Post(botAI, std::move(order));
}
}  // namespace

// Class, race, level, spec and gear score of the bots while all of them are online
void PvpTestArenaJob::CaptureRoster()
{
    // G0e: trace=1 traces the bots from here (before they enter the arena) until the match ends or is torn down
    bool const trace = _params.Trace && NaturalTrace::Selected(_record.MatchId);
    uint32 traced = 0;
    for (size_t index = 0; index < _record.Sides.size(); ++index)
    {
        // G0a: the skill forced on this side, set once here before it is read into the record and counting starts
        uint8 const forcedSkill = index == 0 ? _params.SkillA : _params.SkillB;
        // G0c, CF.335: the side's tactic set, posted as the test constraint row tactics until the tear-down
        std::optional<uint32> const forcedMask = _record.Sides[index].ForcedTacticMask;
        for (PvpTestBotRecord& bot : _record.Sides[index].Bots)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(bot.Guid));
            if (!player)
                continue;

            bot.ClassId = player->getClass();
            bot.RaceId = player->getRace();
            bot.Level = player->GetLevel();
            bot.Spec = AiFactory::GetPlayerSpecName(player);
            if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            {
                if (forcedSkill)
                {
                    botAI->SetPvpSkill(forcedSkill);
                    _skillsApplied = true;
                }

                if (forcedMask && *forcedMask)
                    PostTacticsRow(botAI, *forcedMask);

                bot.GearScore = botAI->GetEquipGearScore(player);
                if (botAI->GetPvpSkill())
                    bot.Skill = botAI->GetPvpSkill();

                bot.CopyOf = botAI->GetTactics().GetAttributeTemplate();
                botAI->SetPvpTestCounting(true);
            }

            if (trace && NaturalTrace::Begin(player, _record.MatchId, index == 0 ? 'A' : 'B', "harness"))
                ++traced;
        }
    }

    if (_params.Trace)
        LOG_INFO("playerbots", "PVPTEST arena {} vs {}: natural trace of match {}: {} bots traced", _sideA.Label,
                 _sideB.Label, _record.MatchId, traced);
}

// Counting on zeroes the executed casts, so the count starts with the fight; off when the match is torn down
void PvpTestArenaJob::SetCounting(bool on)
{
    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
            botAI->SetPvpTestCounting(on);
    }
}

// The battleground's score map dies with the battleground, and a bot that leaves takes its score entry along, so this
// runs on every slow tick while the fight is on and again when the winner is first seen. It only ever fills in: a bot
// whose entry is already gone keeps the values of the last snapshot. A bot that never had a score entry never entered
// the arena; its scores stay zero.
void PvpTestArenaJob::CaptureScores(Battleground const* arena)
{
    if (IsForcedGround(_bgTypeId))
        _record.Score = {arena->GetTeamScore(TEAM_ALLIANCE), arena->GetTeamScore(TEAM_HORDE)};
    auto const* scores = arena->GetPlayerScores();
    for (PvpTestSideRecord& sideRecord : _record.Sides)
    {
        for (PvpTestBotRecord& bot : sideRecord.Bots)
        {
            auto const itr = scores->find(bot.Guid);
            if (itr == scores->end() || !itr->second)
                continue;

            bot.Entered = true;
            bot.Damage = itr->second->GetDamageDone();
            bot.Healing = itr->second->GetHealingDone();
            bot.KillingBlows = itr->second->GetKillingBlows();
            bot.Deaths = itr->second->GetDeaths();
            bot.HonorableKills = itr->second->GetHonorableKills();

            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(bot.Guid));
            if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
            {
                PvpTestCounterBlock const& counters = botAI->GetPvpTestCounters();
                bot.Casts = counters.Executed;
                bot.Cc = counters.Cc;
                bot.Tactics = counters.Tactics;
            }
        }
    }
}

PvpTestMatchRecord PvpTestArenaJob::BuildRecord() const
{
    PvpTestMatchRecord record = _record;
    if (_instanceId)
        MatchLog::Merge(_instanceId, record);  // M9: ratings, honor and the like, when the arena's end was seen

    record.Outcome = _result.Outcome;
    record.Winner = _result.Winner;
    record.WinnerSide = _result.WinnerSide;
    record.Reason = _result.Reason;
    record.FailedStage = _result.FailedStage;
    record.FightMs = _result.FightMs;
    record.TotalMs = _result.TotalMs ? _result.TotalMs : _totalMs;
    if (record.Outcome.empty())
    {
        // Only reached for a job dropped by the server shutdown
        bool const unfinished = _stage != Stage::Done;
        record.Outcome = unfinished ? "stopped" : "ended";
        if (unfinished)
        {
            record.FailedStage = StageName(_stage);
            record.Reason = "server shutdown";
        }
    }

    return record;
}

void PvpTestArenaJob::UpdateMonitor(bool slowTick)
{
    // One lookup per tick, so the end status is not missed before the arena closes
    Battleground* arena = sBattlegroundMgr->GetBattleground(_instanceId, _bgTypeId);
    if (!arena)
    {
        _result.Outcome = "ended";
        _result.Reason = "the arena closed before a winner was seen";
        EnterStage(Stage::TearDown);
        return;
    }

    BattlegroundStatus const status = arena->GetStatus();
    if (status == STATUS_IN_PROGRESS && !_fightStarted)
    {
        _fightStarted = true;
        _fightStartMs = _totalMs;
        SetCounting(true);
    }

    if (status == STATUS_IN_PROGRESS)
        WatchPillars(arena);

    if (status == STATUS_WAIT_LEAVE)
    {
        PvPTeamId const winner = arena->GetWinner();
        _result.FightMs = _fightStarted ? _totalMs - _fightStartMs : 0;
        CaptureScores(arena);
        if (winner == PVP_TEAM_ALLIANCE)
        {
            _result.Outcome = "winner";
            _result.Winner = _sideA.Label;
            _result.WinnerSide = "A";
        }
        else if (winner == PVP_TEAM_HORDE)
        {
            _result.Outcome = "winner";
            _result.Winner = _sideB.Label;
            _result.WinnerSide = "B";
        }
        else
            _result.Outcome = "draw";

        EnterStage(Stage::TearDown);
        return;
    }

    if (!slowTick)
        return;

    // The rolling snapshot (C4, F1): the winning side's bots may leave before the end is seen
    if (status == STATUS_IN_PROGRESS)
        CaptureScores(arena);

    if (!_acceptFallbackSent && _stageMs >= AcceptFallbackMs)
        SendAcceptFallback();

    if (_stageMs >= sPlayerbotAIConfig.PvpTest.TimeoutSeconds * MsPerSecond)
    {
        _result.Outcome = "timeout";
        _result.Reason =
            Acore::StringFormat("no winner after {} s, ended as a draw", sPlayerbotAIConfig.PvpTest.TimeoutSeconds);
        _result.FightMs = _fightStarted ? _totalMs - _fightStartMs : 0;
        arena->EndBattleground(PVP_TEAM_NEUTRAL);
        CaptureScores(arena);
        EnterStage(Stage::TearDown);
    }
}

namespace
{
constexpr float PILLAR_TOP_Z = 30.5f;    // above it a unit in a pillar's place stands on the raised top
constexpr float PILLAR_FLOOR_Z = 29.5f;  // below it a unit stands at the arena floor's height (28.3)
}  // namespace

// The Ring of Valor's pillars, read on the world thread between the map updates (pathing PA157, test rows of the
// harness's own matches): a Mark row `pillars` to every member when the pairs away change (id = the away mask, 0x20 the
// gear pair, 0x40 the pulley pair; amount = the pair raised, 1 gear, 2 pulley), and when a member comes into the place
// of a fully raised pillar a Mark row `pillar:top` (on its top) or `pillar:under` (at floor height under it), id = the
// pillar's entry, amount = the member's height x 10
void PvpTestArenaJob::WatchPillars(Battleground* arena)
{
    BattlegroundRV* valor = dynamic_cast<BattlegroundRV*>(arena);
    if (!valor)
        return;

    uint16 const away = arena->GetMovingFloorsAway();
    bool const changed = away != _pillarsAway;
    _pillarsAway = away;
    if (changed)
    {
        Position gearPlace(763.6f, -306.2f, 28.3f);
        Position pulleyPlace(723.6f, -284.5f, 28.3f);
        GameObject const* gear = valor->GetPillarAtPosition(&gearPlace);
        GameObject const* pulley = valor->GetPillarAtPosition(&pulleyPlace);
        uint32 raised = 0;
        if (gear && gear->GetGoState() == GO_STATE_ACTIVE)
            raised = 1;
        else if (pulley && pulley->GetGoState() == GO_STATE_ACTIVE)
            raised = 2;

        LOG_INFO("playerbots", "PVPTEST pillars: arena {} away {:#04x} raised {}", _instanceId, away,
                 raised == 1 ? "gear" : (raised == 2 ? "pulley" : "none"));
        for (ObjectGuid const& guid : AllMembers())
            if (Player* bot = ObjectAccessor::FindPlayer(guid); bot && bot->GetBattleground() == arena)
                EventLog::Emit(bot, EventLog::EventType::Mark, "pillars", away, raised);
    }

    for (ObjectGuid const& guid : AllMembers())
    {
        Player* bot = ObjectAccessor::FindPlayer(guid);
        if (!bot || bot->GetBattleground() != arena || !bot->IsAlive())
            continue;

        GameObject* pillar = valor->GetPillarAtPosition(bot);
        StaticTransport const* moving = pillar ? pillar->ToStaticTransport() : nullptr;
        bool const raised = moving && pillar->GetGoState() == GO_STATE_ACTIVE &&
                            moving->GetPathProgress() >= moving->GetPauseTime();
        float const z = bot->GetPositionZ();
        uint32 place = 0;
        if (raised && z > PILLAR_TOP_Z)
            place = pillar->GetEntry() * 2 + 1;
        else if (raised && z < PILLAR_FLOOR_Z)
            place = pillar->GetEntry() * 2;

        uint32& last = _pillarPlaces[guid.GetRawValue()];
        if (place == last)
            continue;

        last = place;
        if (!place)
            continue;

        char const* word = place % 2 ? "pillar:top" : "pillar:under";
        LOG_INFO("playerbots", "PVPTEST {}: {} on {} at ({:.1f}, {:.1f}, {:.1f})", word, bot->GetName(),
                 pillar->GetEntry(), bot->GetPositionX(), bot->GetPositionY(), z);
        EventLog::Emit(bot, EventLog::EventType::Mark, word, pillar->GetEntry(), std::lround(z * 10.0f));
    }
}

bool PvpTestMgr::HandlePillarsCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::vector<std::string> const tokens = Tokenize(args ? args : "");
    if (tokens.size() != 2 || (tokens[1] != "a" && tokens[1] != "b"))
        return CommandFail(handler, "Usage: .playerbots pvptest pillars <bot> a|b (a: the gear pillars, b: the "
                                    "pulley pillars raised now)");

    Player* bot = ObjectAccessor::FindPlayerByName(tokens[0]);
    BattlegroundRV* valor = bot ? dynamic_cast<BattlegroundRV*>(bot->GetBattleground()) : nullptr;
    if (!valor || valor->GetStatus() != STATUS_IN_PROGRESS)
        return CommandFail(handler, Acore::StringFormat("{} is in no running Ring of Valor match", tokens[0]));

    bool const switched = valor->RaisePillars(tokens[1] == "a");
    handler->PSendSysMessage("PVPTEST pillars: {} arena {} pair {} raised ({})", bot->GetName(),
                             valor->GetInstanceID(), tokens[1], switched ? "switched" : "already");
    return true;
}

// Bots accept through BGStatusAction when the invite packet reaches them; this sends the same accept for any bot
// whose AI has not done so in time
void PvpTestArenaJob::SendAcceptFallback()
{
    _acceptFallbackSent = true;
    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player || player->InBattleground() || !player->IsInvitedForBattlegroundQueueType(_queueTypeId))
            continue;

        WorldPacket packet(CMSG_BATTLEFIELD_PORT, 20);
        uint8 const arenaType = IsForcedGround(_bgTypeId) ? 0 : _params.ArenaType;  // WLO3b: a battleground
        packet << arenaType << uint8(0) << uint32(_bgTypeId) << BattlefieldPortUnknown << BattlefieldPortAccept;
        player->GetSession()->QueuePacket(new WorldPacket(packet));
        LOG_INFO("playerbots", "PVPTEST arena {} vs {}: {} had not entered after {} s, accept sent", _sideA.Label,
                 _sideB.Label, player->GetName(), AcceptFallbackMs / MsPerSecond);
    }
}

void PvpTestArenaJob::UpdateTearDown()
{
    bool pending = false;
    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player)
            continue;

        if (player->InBattleground())
        {
            player->LeaveBattleground();
            pending = true;
            continue;
        }

        // Invited but never entered
        if (_queueTypeId != BATTLEGROUND_QUEUE_NONE &&
            player->InBattlegroundQueueForBattlegroundQueueType(_queueTypeId))
        {
            sBattlegroundMgr->GetBattlegroundQueue(_queueTypeId).RemovePlayer(guid, true);
            player->RemoveBattlegroundQueueId(_queueTypeId);
        }

        if (!player->IsInWorld() || player->IsBeingTeleported())
            pending = true;
    }

    if (pending && _stageMs < TearDownTimeoutMs)
        return;

    FinishTearDown(pending);
}

// G0a: the forced skills were in memory only; the stored profile (never touched by the harness) gives them back. A bot
// that logged out meanwhile reloads its profile at login.
void PvpTestArenaJob::RestoreSkills()
{
    if (!_skillsApplied)
        return;

    for (PvpTestSide const* side : {&_sideA, &_sideB})
    {
        if (!(side == &_sideA ? _params.SkillA : _params.SkillB))
            continue;

        for (ObjectGuid const& guid : side->Members)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(guid);
            PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
            if (!botAI)
                continue;

            auto const profile = BotProfileMgr::instance().Find(guid.GetCounter());
            botAI->SetPvpSkill(profile ? profile->Skill : 0, profile ? BotProfileMgr::FirstRoll(*profile) : 0);
        }
    }

    _skillsApplied = false;
}

// G0j-b: a copy template must be online for its talents and loadout (logged in once, waited for like a member, and
// logged out at the tear-down); false when it failed the job (hosted away)
bool PvpTestArenaJob::GatherTemplates(std::vector<std::string>& waiting)
{
    for (size_t index = 0; index < _templateLoginRequested.size(); ++index)
    {
        uint32 const templateGuid = index == 0 ? _params.CopyA : _params.CopyB;
        if (templateGuid && LadderMgr::Instance().IsAway(templateGuid))
        {
            Fail(Acore::StringFormat("copy template guid {} is not hosted on this server (its ladder team is away)",
                                     templateGuid));
            return false;
        }

        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(templateGuid);
        Player* player = templateGuid ? ObjectAccessor::FindConnectedPlayer(guid) : nullptr;
        if (!templateGuid || (player && player->IsInWorld()))
            continue;

        if (!_templateLoginRequested[index])
        {
            _templateLoginRequested[index] = true;
            sRandomPlayerbotMgr.AddPlayerBot(guid, 0);
        }

        waiting.push_back(Acore::StringFormat("copy template guid {}", templateGuid));
    }

    return true;
}

// G0j-b: every member of a side with a template becomes its copy (the template itself plays as itself; a copy
// pinned by a command stays pinned after the match)
bool PvpTestArenaJob::ApplyCopies(std::string& error)
{
    LabCopyMgr& copies = LabCopyMgr::Instance();
    for (PvpTestSide const* side : {&_sideA, &_sideB})
    {
        uint32 const templateGuid = side == &_sideA ? _params.CopyA : _params.CopyB;
        if (!templateGuid)
            continue;

        Player* templatePlayer =
            ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(templateGuid));
        if (!templatePlayer)
        {
            error = Acore::StringFormat("copy template guid {} is offline", templateGuid);
            return false;
        }

        for (size_t index = 0; index < side->Members.size(); ++index)
        {
            uint32 const guid = side->Members[index].GetCounter();
            Player* player = ObjectAccessor::FindConnectedPlayer(side->Members[index]);
            PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
            // Already this template's copy only when the online AI says so too (not a record a logout left behind)
            if (guid == templateGuid || (botAI && botAI->GetTactics().GetAttributeTemplate() == templateGuid &&
                                         copies.TemplateOf(guid) == templateGuid))
                continue;

            std::string pinError;
            std::string detail;
            if (!player || !copies.Pin(templatePlayer, player, pinError, detail))
            {
                error = Acore::StringFormat("{} cannot copy {}: {}", side->Names[index], templatePlayer->GetName(),
                                            player ? pinError : std::string("offline"));
                return false;
            }

            _copiesPinned.push_back(guid);
        }
    }

    _copiesApplied = true;
    LOG_INFO("playerbots", "PVPTEST arena {} vs {}: {} lab copies pinned", _sideA.Label, _sideB.Label,
             _copiesPinned.size());
    return true;
}

void PvpTestArenaJob::RestoreCopies()
{
    for (uint32 guid : _copiesPinned)
    {
        std::string error;
        std::string detail;
        if (!LabCopyMgr::Instance().Unpin(guid, error, detail))
            LOG_WARN("playerbots", "PVPTEST arena {} vs {}: unpin of copy guid {}: {}", _sideA.Label, _sideB.Label,
                     guid, error);
    }

    _copiesPinned.clear();

    // The templates this job logged in go again (not one that plays in the match)
    std::vector<ObjectGuid> const members = AllMembers();
    for (size_t index = 0; index < _templateLoginRequested.size(); ++index)
    {
        uint32 const templateGuid = index == 0 ? _params.CopyA : _params.CopyB;
        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(templateGuid);
        if (!_templateLoginRequested[index] || std::find(members.begin(), members.end(), guid) != members.end())
            continue;

        _templateLoginRequested[index] = false;
        if (sRandomPlayerbotMgr.GetPlayerBot(guid))
            sRandomPlayerbotMgr.LogoutPlayerBot(guid);
    }
}

void PvpTestArenaJob::FinishTearDown(bool timedOut)
{
    for (PvpTestSide* side : {&_sideA, &_sideB})
    {
        if (side->GroupId)
        {
            if (Group* group = sGroupMgr->GetGroupByGUID(side->GroupId))
                group->Disband(true);
        }

        side->GroupId = 0;
    }

    SetCounting(false);
    // CF.335: the sides' tactics rows end with the match
    for (PvpTestSideRecord const& side : _record.Sides)
    {
        if (!side.ForcedTacticMask.value_or(0))
            continue;

        for (PvpTestBotRecord const& bot : side.Bots)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(bot.Guid));
            if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
                PostTacticsRow(botAI, 0);
        }
    }

    RestoreSkills();
    RestoreCopies();
    if (NaturalTrace::Any())
        NaturalTrace::EndMatch(_record.MatchId);

    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!botAI)
            continue;

        botAI->Reset();
        botAI->ResetStrategies(!sRandomPlayerbotMgr.IsRandomBot(player));
    }

    if (timedOut)
        _result.Reason += Acore::StringFormat("{}tear-down timed out after {} s", _result.Reason.empty() ? "" : "; ",
                                              TearDownTimeoutMs / MsPerSecond);

    if (_result.Outcome.empty())
        _result.Outcome = "ended";

    _result.TotalMs = _totalMs;
    EnterStage(Stage::Done);
}

std::string PvpTestArenaJob::Describe() const
{
    return Acore::StringFormat(
        "PVPTEST arena {} vs {}: stage {} for {} s, total {}, map {}, rated {}, seed {}, match {}",
        DescribeSide(_sideA), DescribeSide(_sideB), StageName(_stage), _stageMs / MsPerSecond, FormatDuration(_totalMs),
        _result.Map.empty() ? "(not created)" : _result.Map, _params.Rated ? 1 : 0, _params.Seed, _params.MatchId);
}

std::string PvpTestArenaJob::ResultLine() const
{
    std::string const head = Acore::StringFormat("PVPTEST arena {} vs {}: ", _sideA.Label, _sideB.Label);
    std::string const tail =
        Acore::StringFormat(", map {}, rated {}, seed {}, match {}", _result.Map.empty() ? "-" : _result.Map,
                            _params.Rated ? 1 : 0, _params.Seed, _params.MatchId);
    std::string const reason = _result.Reason.empty() ? "" : " (" + _result.Reason + ")";
    if (_result.Outcome == "failed" || _result.Outcome == "stopped")
        return head + _result.Outcome + " in stage " + _result.FailedStage + reason + tail;

    std::string const durations = Acore::StringFormat(" after {} of fighting (total {})",
                                                      FormatDuration(_result.FightMs), FormatDuration(_result.TotalMs));
    if (_result.Outcome == "winner")
        return head + "Winner: " + _result.Winner + durations + reason + tail;

    return head + _result.Outcome + durations + reason + tail;
}

namespace
{
// Fisher-Yates with the seeded generator, so a seed draws the same order on every platform
template <typename T>
void Shuffle(std::vector<T>& items, uint32 seed)
{
    std::mt19937 generator(seed);
    for (size_t index = items.size(); index > 1; --index)
        std::swap(items[index - 1], items[generator() % index]);
}

char const* PoolName(PvpTestPool pool)
{
    switch (pool)
    {
        case PvpTestPool::Random:
            return "random";
        case PvpTestPool::Teams:
            return "teams";
        case PvpTestPool::Bots:
            return "bots";
        case PvpTestPool::Comps:
            return "comps";
    }

    return "unknown";
}

bool SidesOverlap(PvpTestSide const& first, PvpTestSide const& second)
{
    return std::any_of(
        first.Members.begin(), first.Members.end(), [&second](ObjectGuid const& guid)
        { return std::find(second.Members.begin(), second.Members.end(), guid) != second.Members.end(); });
}

// The record of a plan match that could not be set up: the roster as far as the draw gave one, outcome failed
PvpTestMatchRecord SetupFailureRecord(PvpTestArenaParams const& params, std::string const& error)
{
    PvpTestMatchRecord record;
    record.Id = params.MatchId;
    MatchLog::Stamp(record);
    record.PlanId = params.PlanId;
    record.Index = params.PlanIndex;
    record.StartTime = PvpTestRecordWriter::IsoTimeNow();
    record.Seed = params.Seed;
    record.ArenaType = params.ArenaType;
    record.Rated = params.Rated;
    if (Battleground* bgTemplate = sBattlegroundMgr->GetBattlegroundTemplate(params.Map))
        record.Map = bgTemplate->GetName();

    record.Outcome = "failed";
    record.Reason = error;
    record.FailedStage = "resolve";
    std::array<std::string const*, 2> const specs = {{&params.SideA, &params.SideB}};
    for (size_t index = 0; index < record.Sides.size(); ++index)
    {
        PvpTestSideRecord& side = record.Sides[index];
        side.Label = *specs[index];
        side.Side = index == 0 ? 'A' : 'B';
        side.Faction = index == 0 ? "alliance" : "horde";
        if (side.Label.find(',') == std::string::npos)
            continue;  // an arena team name: its members were not resolved

        for (std::string name : Split(side.Label, ','))
        {
            PvpTestBotRecord bot;
            bot.Name = name;
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (CharacterCacheEntry const* entry =
                    guid.IsEmpty() ? nullptr : sCharacterCache->GetCharacterCacheByGuid(guid))
            {
                bot.Guid = guid.GetCounter();
                bot.ClassId = entry->Class;
                bot.RaceId = entry->Race;
                bot.Level = entry->Level;
            }

            side.Bots.push_back(std::move(bot));
        }
    }

    return record;
}
}  // namespace

void PvpTestMgr::Update(uint32 diff)
{
    if (_jobs.empty() && _fightJobs.empty() && !_plan)
        return;

    for (std::unique_ptr<PvpTestArenaJob>& job : _jobs)
        job->Update(diff);

    for (std::unique_ptr<PvpTestFightJob>& job : _fightJobs)
        job->Update(diff);

    for (auto itr = _jobs.begin(); itr != _jobs.end();)
    {
        if (!(*itr)->IsDone())
        {
            ++itr;
            continue;
        }

        Report(**itr);
        itr = _jobs.erase(itr);
    }

    for (auto itr = _fightJobs.begin(); itr != _fightJobs.end();)
    {
        if (!(*itr)->IsDone())
        {
            ++itr;
            continue;
        }

        ReportFight(**itr);
        itr = _fightJobs.erase(itr);
    }

    if (!_plan)
        return;

    _planTickMs += diff;
    if (_planTickMs >= TickIntervalMs)
    {
        _planTickMs = 0;
        UpdatePlan();
    }
}

void PvpTestMgr::Shutdown()
{
    // A job that did not finish still leaves its (stopped) record
    for (std::unique_ptr<PvpTestArenaJob> const& job : _jobs)
        PvpTestRecordWriter::Instance().Write(job->BuildRecord());

    for (std::unique_ptr<PvpTestFightJob> const& job : _fightJobs)
        PvpTestRecordWriter::Instance().Write(job->BuildRecord());

    _jobs.clear();
    _fightJobs.clear();
    _plan.reset();
    PvpTestRecordWriter::Instance().Shutdown();
}

// The command returns before the match ends, so the result goes to the log, to the issuing player if still online
// (single matches), and to the status command; the record goes to the writer thread
void PvpTestMgr::Report(PvpTestArenaJob const& job)
{
    _lastResult = job.ResultLine();
    _lastMembers = job.AllMembers();
    PvpTestRecordWriter::Instance().Write(job.BuildRecord());
    LOG_INFO("playerbots", "{}", _lastResult);

    if (_plan && !job.GetPlanId().empty() && job.GetPlanId() == _plan->Id)
    {
        PvpTestResult const& result = job.GetResult();
        ++_plan->Finished;
        if (result.Outcome == "failed")
            ++_plan->Failed;
        else if (result.Outcome == "stopped")
            ++_plan->Stopped;

        _plan->Recent.push_back(Acore::StringFormat("#{} {}{}", job.GetPlanIndex(), result.Outcome,
                                                    result.Winner.empty() ? "" : " " + result.Winner));
        while (_plan->Recent.size() > RecentOutcomeCount)
            _plan->Recent.pop_front();

        return;
    }

    if (Player* issuer = ObjectAccessor::FindConnectedPlayer(job.GetIssuer()))
        ChatHandler(issuer->GetSession()).SendSysMessage(_lastResult);
}

std::set<ObjectGuid> PvpTestMgr::MembersInUse() const
{
    std::set<ObjectGuid> members;
    for (std::unique_ptr<PvpTestArenaJob> const& job : _jobs)
    {
        for (ObjectGuid const& guid : job->AllMembers())
            members.insert(guid);
    }

    for (std::unique_ptr<PvpTestFightJob> const& job : _fightJobs)
    {
        for (ObjectGuid const& guid : job->AllMembers())
            members.insert(guid);
    }

    return members;
}

uint32 PvpTestMgr::ActivePlanJobs() const
{
    return static_cast<uint32>(std::count_if(_jobs.begin(), _jobs.end(), [](std::unique_ptr<PvpTestArenaJob> const& job)
                                             { return !job->GetPlanId().empty(); }));
}

namespace
{
// G0a: the spec names AiFactory::GetPlayerSpecName gives by class and talent tab (the tab order of the enums in
// PlayerbotAI.h), with the long name a command may use as well. Keep in step with AiFactory.cpp; a copy so that this
// harness-only step does not touch AiFactory.h (included nearly everywhere).
struct SpecName
{
    uint8 ClassId;
    uint8 Tab;
    char const* Engine;
    char const* Alias;  // the long name; nullptr when the engine name is the long name already
};

std::array<SpecName, 30> const SpecNames = {{
    {CLASS_WARRIOR, WARRIOR_TAB_ARMS, "arms", nullptr},
    {CLASS_WARRIOR, WARRIOR_TAB_FURY, "fury", nullptr},
    {CLASS_WARRIOR, WARRIOR_TAB_PROTECTION, "prot", "protection"},
    {CLASS_PALADIN, PALADIN_TAB_HOLY, "holy", nullptr},
    {CLASS_PALADIN, PALADIN_TAB_PROTECTION, "prot", "protection"},
    {CLASS_PALADIN, PALADIN_TAB_RETRIBUTION, "retrib", "retribution"},
    {CLASS_HUNTER, HUNTER_TAB_BEAST_MASTERY, "beast", "beastmastery"},
    {CLASS_HUNTER, HUNTER_TAB_MARKSMANSHIP, "marks", "marksmanship"},
    {CLASS_HUNTER, HUNTER_TAB_SURVIVAL, "surv", "survival"},
    {CLASS_ROGUE, ROGUE_TAB_ASSASSINATION, "assas", "assassination"},
    {CLASS_ROGUE, ROGUE_TAB_COMBAT, "combat", nullptr},
    {CLASS_ROGUE, ROGUE_TAB_SUBTLETY, "subtle", "subtlety"},
    {CLASS_PRIEST, PRIEST_TAB_DISCIPLINE, "disc", "discipline"},
    {CLASS_PRIEST, PRIEST_TAB_HOLY, "holy", nullptr},
    {CLASS_PRIEST, PRIEST_TAB_SHADOW, "shadow", nullptr},
    {CLASS_DEATH_KNIGHT, DEATH_KNIGHT_TAB_BLOOD, "blooddps", "blood"},
    {CLASS_DEATH_KNIGHT, DEATH_KNIGHT_TAB_FROST, "frostdps", "frost"},
    {CLASS_DEATH_KNIGHT, DEATH_KNIGHT_TAB_UNHOLY, "unholydps", "unholy"},
    {CLASS_SHAMAN, SHAMAN_TAB_ELEMENTAL, "elem", "elemental"},
    {CLASS_SHAMAN, SHAMAN_TAB_ENHANCEMENT, "enhance", "enhancement"},
    {CLASS_SHAMAN, SHAMAN_TAB_RESTORATION, "resto", "restoration"},
    {CLASS_MAGE, MAGE_TAB_ARCANE, "arcane", nullptr},
    {CLASS_MAGE, MAGE_TAB_FIRE, "fire", nullptr},
    {CLASS_MAGE, MAGE_TAB_FROST, "frost", nullptr},
    {CLASS_WARLOCK, WARLOCK_TAB_AFFLICTION, "afflic", "affliction"},
    {CLASS_WARLOCK, WARLOCK_TAB_DEMONOLOGY, "demo", "demonology"},
    {CLASS_WARLOCK, WARLOCK_TAB_DESTRUCTION, "destro", "destruction"},
    {CLASS_DRUID, DRUID_TAB_BALANCE, "balance", nullptr},
    {CLASS_DRUID, DRUID_TAB_FERAL, "feraldps", "feral"},
    {CLASS_DRUID, DRUID_TAB_RESTORATION, "resto", "restoration"},
}};

constexpr uint8 TalentTabCount = 3;
constexpr uint8 FirstClassId = CLASS_WARRIOR;
constexpr uint8 LastClassId = CLASS_DRUID;

SpecName const* FindSpecByTab(uint8 classId, uint8 tab)
{
    auto const itr = std::find_if(SpecNames.begin(), SpecNames.end(), [classId, tab](SpecName const& spec)
                                  { return spec.ClassId == classId && spec.Tab == tab; });
    return itr == SpecNames.end() ? nullptr : &*itr;
}

// The engine name or the long name, lower case
SpecName const* FindSpecByName(uint8 classId, std::string const& name)
{
    auto const itr = std::find_if(
        SpecNames.begin(), SpecNames.end(), [classId, &name](SpecName const& spec)
        { return spec.ClassId == classId && (name == spec.Engine || (spec.Alias && name == spec.Alias)); });
    return itr == SpecNames.end() ? nullptr : &*itr;
}

// The class named as the records name it (warlock, deathknight), lower case; 0 when unknown
uint8 ParseClassName(std::string const& name)
{
    if (name == "dk" || name == "death_knight" || name == "death-knight")
        return CLASS_DEATH_KNIGHT;

    for (uint8 classId = FirstClassId; classId <= LastClassId; ++classId)
    {
        if (name == PvpTestRecordWriter::ClassName(classId))
            return classId;
    }

    return 0;
}

std::string SlotText(PvpTestCompSlot const& slot)
{
    return PvpTestRecordWriter::ClassName(slot.ClassId) + "/" + slot.Spec;
}

// "warlock/afflic+priest/shadow;mage/fire+mage/frost": comps of arenaType slots each
bool ParseComps(std::string const& list, uint8 arenaType, std::vector<std::vector<PvpTestCompSlot>>& comps,
                std::string& error)
{
    for (std::string const& compText : Split(list, ';'))
    {
        std::vector<PvpTestCompSlot> comp;
        for (std::string const& slotText : Split(compText, '+'))
        {
            std::vector<std::string> const parts = Split(slotText, '/');
            uint8 const classId = parts.size() == 2 ? ParseClassName(ToLower(parts[0])) : 0;
            SpecName const* spec = classId ? FindSpecByName(classId, ToLower(parts[1])) : nullptr;
            if (!spec)
            {
                error = Acore::StringFormat("Bad comp slot '{}' (class/spec, e.g. warlock/afflic)", slotText);
                return false;
            }

            comp.push_back({classId, spec->Engine});
        }

        if (comp.size() != arenaType)
        {
            error = Acore::StringFormat("Comp '{}' has {} slots, a {}v{} match needs {}", compText, comp.size(),
                                        arenaType, arenaType, arenaType);
            return false;
        }

        comps.push_back(std::move(comp));
    }

    if (comps.empty())
    {
        error = "A comps pool lists at least one comp";
        return false;
    }

    return true;
}

// characters.equipmentCache: "<itemId> <enchant>" for each equipment slot; the sum of the items' item levels
uint32 EquipmentItemLevel(std::string const& cache)
{
    std::vector<std::string> const tokens = Split(cache, ' ');
    uint32 total = 0;
    for (size_t slot = 0; slot < EQUIPMENT_SLOT_END && slot * 2 < tokens.size(); ++slot)
    {
        Optional<uint32> const itemId = Acore::StringTo<uint32>(tokens[slot * 2]);
        ItemTemplate const* proto = itemId && *itemId ? sObjectMgr->GetItemTemplate(*itemId) : nullptr;
        if (proto)
            total += proto->ItemLevel;
    }

    return total;
}

// The comps pool's candidates: the maximum-level random bots with their spec and equipment, from two queries when the
// plan starts (none while it runs). The spec follows AiFactory::GetPlayerSpecTab: the tab with the most points in
// the active talent spec (the first on a tie), the class default without points.
void LoadCompCandidates(PvpTestPlan& plan)
{
    struct Build
    {
        PvpTestCandidate Candidate;
        uint32 ActiveMask = 1;
        std::array<uint32, TalentTabCount> Points = {};
    };

    uint32 const maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    QueryResult characters = CharacterDatabase.Query(
        "SELECT guid, class, activeTalentGroup, equipmentCache FROM characters WHERE level = {}", maxLevel);
    if (!characters)
        return;

    std::unordered_map<uint32, Build> builds;
    do
    {
        Field* fields = characters->Fetch();
        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(fields[0].Get<uint32>());
        std::string ignored;
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
        if (!entry || !CheckBot(guid, ignored))
            continue;

        Build& build = builds[guid.GetCounter()];
        build.Candidate.Guid = guid;
        build.Candidate.Name = entry->Name;
        build.Candidate.ClassId = fields[1].Get<uint8>();
        build.ActiveMask = 1u << fields[2].Get<uint8>();
        build.Candidate.ItemLevel = EquipmentItemLevel(fields[3].Get<std::string>());
    } while (characters->NextRow());

    QueryResult talents = CharacterDatabase.Query(
        "SELECT t.guid, t.spell, t.specMask FROM character_talent t JOIN characters c ON c.guid = t.guid "
        "WHERE c.level = {}",
        maxLevel);
    if (talents)
    {
        do
        {
            Field* fields = talents->Fetch();
            auto const itr = builds.find(fields[0].Get<uint32>());
            if (itr == builds.end() || !(itr->second.ActiveMask & fields[2].Get<uint8>()))
                continue;

            uint32 const spellId = fields[1].Get<uint32>();
            TalentSpellPos const* talentPos = GetTalentSpellPos(spellId);
            TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
            if (!talentInfo)
                continue;

            uint32 const* tabPages = GetTalentTabPages(itr->second.Candidate.ClassId);
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
            uint32 const rank = spellInfo ? spellInfo->GetRank() : 1;
            for (uint8 tab = 0; tab < TalentTabCount; ++tab)
            {
                if (talentInfo->TalentTab == tabPages[tab])
                    itr->second.Points[tab] += rank;
            }
        } while (talents->NextRow());
    }

    for (auto& entry : builds)
    {
        Build& build = entry.second;
        uint8 tab = 0;
        switch (build.Candidate.ClassId)
        {
            case CLASS_MAGE:
                tab = MAGE_TAB_FROST;
                break;
            case CLASS_PALADIN:
                tab = PALADIN_TAB_RETRIBUTION;
                break;
            case CLASS_PRIEST:
                tab = PRIEST_TAB_HOLY;
                break;
            case CLASS_WARLOCK:
                tab = WARLOCK_TAB_DEMONOLOGY;
                break;
            default:
                break;
        }

        if (build.Points[0] + build.Points[1] + build.Points[2] > 0)
        {
            tab = 0;
            for (uint8 other = 1; other < TalentTabCount; ++other)
            {
                if (build.Points[other] > build.Points[tab])
                    tab = other;
            }
        }

        SpecName const* spec = FindSpecByTab(build.Candidate.ClassId, tab);
        if (!spec)
            continue;

        build.Candidate.Spec = spec->Engine;
        plan.CompCandidates.push_back(std::move(build.Candidate));
    }

    std::sort(plan.CompCandidates.begin(), plan.CompCandidates.end(),
              [](PvpTestCandidate const& first, PvpTestCandidate const& second) { return first.Guid < second.Guid; });
}

// The comps draw: per slot side A takes a free bot of the class and spec (seeded), side B the free one of the same
// class and spec whose equipment is nearest in item level; no bot twice. A slot with fewer than two free bots sets the
// plan's wait reason and the draw gives no roster.
bool DrawCompRoster(PvpTestPlan& plan, std::set<ObjectGuid> const& inUse, PvpTestArenaParams& params)
{
    std::vector<PvpTestCompSlot> const& comp = plan.Comps[plan.Launched % plan.Comps.size()];
    std::set<ObjectGuid> taken(inUse);
    std::string shortage;
    for (size_t slot = 0; slot < comp.size(); ++slot)
    {
        PvpTestCompSlot const& wanted = comp[slot];
        std::vector<PvpTestCandidate const*> usable;
        uint32 inPool = 0;
        for (PvpTestCandidate const& candidate : plan.CompCandidates)
        {
            if (candidate.ClassId != wanted.ClassId || candidate.Spec != wanted.Spec)
                continue;

            ++inPool;
            if (taken.count(candidate.Guid))
                continue;

            if (Player* player = ObjectAccessor::FindConnectedPlayer(candidate.Guid))
            {
                PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
                if (!botAI || botAI->HasGameClientMaster())
                    continue;
            }

            usable.push_back(&candidate);
        }

        if (usable.size() < 2)
        {
            shortage += Acore::StringFormat("{}{} free {}/2 ({} in the pool)", shortage.empty() ? "" : ", ",
                                            SlotText(wanted), usable.size(), inPool);
            continue;
        }

        std::mt19937 generator(params.Seed + static_cast<uint32>(slot));
        PvpTestCandidate const* first = usable[generator() % usable.size()];
        auto const distance = [first](PvpTestCandidate const* other)
        {
            return first->ItemLevel > other->ItemLevel ? first->ItemLevel - other->ItemLevel
                                                       : other->ItemLevel - first->ItemLevel;
        };
        PvpTestCandidate const* second = nullptr;
        for (PvpTestCandidate const* candidate : usable)
        {
            if (candidate != first && (!second || distance(candidate) < distance(second)))
                second = candidate;
        }

        taken.insert(first->Guid);
        taken.insert(second->Guid);
        params.SideA += params.SideA.empty() ? first->Name : "," + first->Name;
        params.SideB += params.SideB.empty() ? second->Name : "," + second->Name;
        params.CompA.push_back(SlotText(wanted));
        params.CompB.push_back(SlotText(wanted));
    }

    plan.WaitReason = shortage;
    return shortage.empty();
}

// G0c, CF.335: a side's tactic set, an edit of the empty mask checked against the names here so the match starts
// with a valid one. An edit that takes out a tactic of a base scope is refused: it is every bot's rule there (CF.342)
bool ParseTactics(std::string const& value, std::optional<std::string>& tactics, std::string& error)
{
    uint32 mask = 0;
    if (!ApplyTacticMaskEdit(0, value, mask, error))
        return false;

    uint32 kept = 0;
    if (value.find('-') != std::string::npos && ApplyTacticMaskEdit(TACTIC_ALL_MASK, value, kept, error) &&
        (TacticsWithBaseScope() & ~kept) != 0)
    {
        error = Acore::StringFormat(
            "tactics '{}': {} cannot be switched off, their base scope makes them every "
            "bot's rule there",
            value, FormatTacticMask(TacticsWithBaseScope() & ~kept));
        return false;
    }

    tactics = value;
    return true;
}

bool ParseSkill(std::string const& value, uint8& skill, std::string& error)
{
    Optional<uint32> const number = Acore::StringTo<uint32>(value);
    if (!number || *number < BotProfileMgr::MinSkill || *number > BotProfileMgr::MaxSkill)
    {
        error = Acore::StringFormat("Skill '{}' is not a number from {} to {}", value,
                                    static_cast<uint32>(BotProfileMgr::MinSkill),
                                    static_cast<uint32>(BotProfileMgr::MaxSkill));
        return false;
    }

    skill = static_cast<uint8>(*number);
    return true;
}
}  // namespace

// Fills the two sides of the next match from the pool, leaving out the bots in use and any bot with a real player.
// Returns false when the pool cannot give a roster now.
bool PvpTestMgr::DrawRoster(PvpTestPlan& plan, std::set<ObjectGuid> const& inUse, PvpTestArenaParams& params)
{
    if (plan.Pool == PvpTestPool::Comps)
        return DrawCompRoster(plan, inUse, params);

    if (plan.Pool == PvpTestPool::Teams)
    {
        std::vector<size_t> order;
        for (size_t index = 0; index < plan.Teams.size(); ++index)
        {
            PvpTestSide const& team = plan.Teams[index];
            if (std::none_of(team.Members.begin(), team.Members.end(),
                             [&inUse](ObjectGuid const& guid) { return inUse.count(guid) > 0; }))
                order.push_back(index);
        }

        Shuffle(order, params.Seed);
        for (size_t first = 0; first < order.size(); ++first)
        {
            for (size_t second = first + 1; second < order.size(); ++second)
            {
                if (SidesOverlap(plan.Teams[order[first]], plan.Teams[order[second]]))
                    continue;

                params.SideA = plan.Teams[order[first]].Label;
                params.SideB = plan.Teams[order[second]].Label;
                return true;
            }
        }

        return false;
    }

    std::vector<ObjectGuid> available;
    for (ObjectGuid const& guid : plan.Candidates)
    {
        if (inUse.count(guid))
            continue;

        if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
        {
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
            if (!botAI || botAI->HasGameClientMaster())
                continue;
        }

        available.push_back(guid);
    }

    size_t const perSide = params.ArenaType;
    if (available.size() < perSide * 2)
        return false;

    Shuffle(available, params.Seed);
    for (size_t index = 0; index < perSide * 2; ++index)
    {
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(available[index]);
        if (!entry)
            return false;

        std::string& side = index < perSide ? params.SideA : params.SideB;
        side += side.empty() ? entry->Name : "," + entry->Name;
    }

    return true;
}

// Launches matches up to the concurrency cap; a pool that cannot give a free roster waits for a running match
bool PvpTestMgr::LaunchPlanMatch(std::string& error)
{
    PvpTestArenaParams params;
    params.Seed = _plan->SeedBase + _plan->Launched;
    if (!DrawRoster(*_plan, MembersInUse(), params))
        return false;

    // G0a: skill=<hi>:<lo>: side A is high on odd matches and low on even ones
    if (_plan->SkillHigh)
    {
        bool const sideAHigh = (_plan->Launched + 1) % 2 == 1;
        params.SkillA = sideAHigh ? _plan->SkillHigh : _plan->SkillLow;
        params.SkillB = sideAHigh ? _plan->SkillLow : _plan->SkillHigh;
    }

    params.TacticsA = _plan->TacticsA;
    params.TacticsB = _plan->TacticsB;
    params.Trace = _plan->Trace;
    params.PlanId = _plan->Id;
    params.PlanIndex = _plan->Launched + 1;
    params.MatchId = Acore::StringFormat("m-{}-{}", _plan->Id, params.PlanIndex);
    PvpTestSide sideA;
    PvpTestSide sideB;
    if (!ChooseMap(_plan->MapKey, params, error) || !PvpTestArenaJob::Resolve(params, sideA, sideB, error))
    {
        // C4, F2: the match counts as launched, finished and failed, leaves a record and the plan goes on
        ++_plan->Launched;
        ++_plan->Finished;
        ++_plan->Failed;
        PvpTestRecordWriter::Instance().Write(SetupFailureRecord(params, error));
        _lastResult = Acore::StringFormat("PVPTEST plan {} match {}: failed in stage resolve ({}), seed {}", _plan->Id,
                                          params.PlanIndex, error, params.Seed);
        LOG_INFO("playerbots", "{}", _lastResult);
        _plan->Recent.push_back(Acore::StringFormat("#{} failed", params.PlanIndex));
        while (_plan->Recent.size() > RecentOutcomeCount)
            _plan->Recent.pop_front();

        error.clear();
        return true;
    }

    ++_plan->Launched;
    std::unique_ptr<PvpTestArenaJob> job =
        std::make_unique<PvpTestArenaJob>(params, std::move(sideA), std::move(sideB), _plan->Issuer);
    LOG_INFO("playerbots", "{}", job->Describe());
    _jobs.push_back(std::move(job));
    return true;
}

// The plan tick, every 500 ms
void PvpTestMgr::UpdatePlan()
{
    PvpTestPlan& plan = *_plan;
    if (!plan.StopRequested && plan.EndedEarly.empty())
    {
        while (plan.Launched < plan.Total && ActivePlanJobs() < plan.Concurrency)
        {
            std::string error;
            uint32 const failedBefore = plan.Failed;
            if (LaunchPlanMatch(error))
            {
                // A launch error leaves a failed record; the next match waits for the next tick, so an error that
                // repeats cannot write the whole plan at once
                if (plan.Failed != failedBefore)
                    break;

                continue;
            }

            // No error means the free bots are short, which a running match will end
            if (!error.empty())
                plan.EndedEarly = error;
            else if (_jobs.empty() && plan.Pool != PvpTestPool::Comps)  // a short comp waits (WaitReason), not ends
                plan.EndedEarly = "the pool has no free roster for another match";

            break;
        }
    }

    bool const nothingMoreToLaunch = plan.StopRequested || !plan.EndedEarly.empty() || plan.Launched >= plan.Total;
    if (nothingMoreToLaunch && ActivePlanJobs() == 0)
        FinishPlan();
}

std::string PvpTestMgr::DescribePlan() const
{
    PvpTestPlan const& plan = *_plan;
    std::string recent;
    for (std::string const& outcome : plan.Recent)
        recent += recent.empty() ? outcome : "; " + outcome;

    return Acore::StringFormat(
        "PVPTEST plan {}: total {}, launched {}, finished {} (failed {}, stopped {}), active {}, concurrency {}, seed "
        "base {}, pool {}, map {}{}{}{}{}; last: {}; records: {}",
        plan.Id, plan.Total, plan.Launched, plan.Finished, plan.Failed, plan.Stopped, ActivePlanJobs(),
        plan.Concurrency, plan.SeedBase, PoolName(plan.Pool), plan.MapKey,
        plan.SkillHigh ? Acore::StringFormat(", skill {}:{}", plan.SkillHigh, plan.SkillLow) : std::string(),
        plan.StopRequested ? " (stopped)" : "",
        plan.EndedEarly.empty() ? "" : " (ended early: " + plan.EndedEarly + ")",
        plan.WaitReason.empty() ? "" : " (waiting: " + plan.WaitReason + ")", recent.empty() ? "-" : recent,
        PvpTestRecordWriter::TodayFile());
}

void PvpTestMgr::FinishPlan()
{
    _lastPlan = DescribePlan();
    LOG_INFO("playerbots", "{}", _lastPlan);
    if (Player* issuer = ObjectAccessor::FindConnectedPlayer(_plan->Issuer))
        ChatHandler(issuer->GetSession()).SendSysMessage(_lastPlan);

    _plan.reset();
}

bool PvpTestMgr::HandleArenaCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        return CommandFail(handler, "A pvptest plan runs (.playerbots pvptest plan status | stop)");

    PvpTestArenaParams params;
    std::string mapKey = "random";
    bool seedGiven = false;
    std::vector<std::string> sides;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        size_t const equals = token.find('=');
        if (equals == std::string::npos)
        {
            sides.push_back(token);
            continue;
        }

        std::string const key = ToLower(token.substr(0, equals));
        std::string const value = token.substr(equals + 1);
        if (key == "map")
            mapKey = ToLower(value);
        else if (key == "rated" && (value == "0" || value == "1"))
            params.Rated = value == "1";
        else if (key == "seed" && Acore::StringTo<uint32>(value))
        {
            params.Seed = *Acore::StringTo<uint32>(value);
            seedGiven = true;
        }
        else if ((key == "skilla" || key == "skillb") && !value.empty())
        {
            std::string skillError;
            if (!ParseSkill(value, key == "skilla" ? params.SkillA : params.SkillB, skillError))
                return CommandFail(handler, skillError);
        }
        else if (key == "tacticsa" || key == "tacticsb")
        {
            std::string tacticsError;
            if (!ParseTactics(value, key == "tacticsa" ? params.TacticsA : params.TacticsB, tacticsError))
                return CommandFail(handler, Acore::StringFormat("Bad option '{}': {}", token, tacticsError));
        }
        else if ((key == "plana" || key == "planb") && !value.empty())
        {
            // Before any bot is moved: a match that is made and then refused would stay
            if (!SidePlans::IsOrder(ToLower(value)))
                return CommandFail(handler, Acore::StringFormat("Bad option '{}': off or known rule:number", token));
            (key == "plana" ? params.PlanA : params.PlanB) = ToLower(value);
        }
        else if (key == "trace" && (value == "0" || value == "1"))
        {
            if (value == "1" && !sPlayerbotAIConfig.NaturalTraceConfig.Enable)
                return CommandFail(handler, "trace=1 needs Playerbots.Natural.Trace.Enable = 1");

            params.Trace = value == "1";
        }
        else if ((key == "copya" || key == "copyb") && !value.empty())
        {
            std::string name = value;
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (guid.IsEmpty())
                return CommandFail(handler,
                                   Acore::StringFormat("Bad option '{}': no character named '{}'", token, value));

            (key == "copya" ? params.CopyA : params.CopyB) = guid.GetCounter();
        }
        else
            return CommandFail(handler, Acore::StringFormat("Bad option '{}'. {}", token, Usage));
    }

    if (sides.size() != 2)
        return CommandFail(handler, Usage);
    // loadouts WLO3: a name roster gives the match size (2v2, 3v3 or 5v5); a team name keeps 2v2
    if (sides[0].find(',') != std::string::npos)
    {
        size_t const size = 1 + std::count(sides[0].begin(), sides[0].end(), ',');
        ForcedGround const* const ground = FindForcedGround(mapKey);
        if (size != 2 && size != 3 && size != 5 && (!ground || size != ground->Roster))
            return CommandFail(handler, Acore::StringFormat("A roster of {} names: a match is 2v2, 3v3 or 5v5, or "
                                                            "a full side with map=ws|ab",
                                                            size));
        params.ArenaType = static_cast<uint8>(size);
    }

    if ((params.CopyA && params.SkillA) || (params.CopyB && params.SkillB))
        return CommandFail(handler, "copyA / copyB give the template's skill: leave skillA / skillB out");

    if ((params.CopyA || params.CopyB) && !LabCopyMgr::IsLabServer())
        return CommandFail(handler, "copyA / copyB only on a lab (Playerbots.Ladder.ServerId lab*)");

    params.SideA = sides[0];
    params.SideB = sides[1];
    if (!seedGiven)
        params.Seed = urand(1, std::numeric_limits<int32>::max());

    std::string error;
    PvpTestSide sideA;
    PvpTestSide sideB;
    if (!ChooseMap(mapKey, params, error) || !PvpTestArenaJob::Resolve(params, sideA, sideB, error))
        return CommandFail(handler, error);

    if (params.Rated && IsForcedGround(params.Map))
        return CommandFail(handler, "a battleground plays unrated");

    if ((params.PlanA || params.PlanB) && !IsForcedGround(params.Map))
        return CommandFail(handler, "planA / planB only with map=ws|ab");

    std::set<ObjectGuid> const inUse = manager.MembersInUse();
    for (PvpTestSide const* side : {&sideA, &sideB})
    {
        for (ObjectGuid const& guid : side->Members)
        {
            if (inUse.count(guid))
                return CommandFail(handler, "A bot of this match is in another pvptest job already");
        }
    }

    params.MatchId = Acore::StringFormat("m-single-{}-{}", GetEpochTime().count(), ++manager._singleCounter);
    WorldSession* session = handler->GetSession();
    ObjectGuid const issuer = session && session->GetPlayer() ? session->GetPlayer()->GetGUID() : ObjectGuid::Empty;
    std::unique_ptr<PvpTestArenaJob> job =
        std::make_unique<PvpTestArenaJob>(params, std::move(sideA), std::move(sideB), issuer);
    handler->PSendSysMessage("{} (the result follows in the log as PVPTEST and in .playerbots pvptest status)",
                             job->Describe());
    manager._jobs.push_back(std::move(job));
    return true;
}

bool PvpTestMgr::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        handler->SendSysMessage(manager.DescribePlan());

    if (manager._jobs.empty() && manager._fightJobs.empty())
    {
        handler->SendSysMessage("No pvptest job runs");
        if (!manager._lastResult.empty())
            handler->PSendSysMessage("Last result: {}", manager._lastResult);

        for (ObjectGuid const& guid : manager._lastMembers)
            handler->SendSysMessage(DescribeMember(guid));

        return true;
    }

    for (std::unique_ptr<PvpTestArenaJob> const& job : manager._jobs)
    {
        handler->SendSysMessage(job->Describe());
        for (ObjectGuid const& guid : job->AllMembers())
            handler->SendSysMessage(DescribeMember(guid));
    }

    for (std::unique_ptr<PvpTestFightJob> const& job : manager._fightJobs)
    {
        handler->SendSysMessage(job->Describe());
        for (ObjectGuid const& guid : job->AllMembers())
            handler->SendSysMessage(DescribeMember(guid));
    }

    return true;
}

bool PvpTestMgr::HandleStopCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._jobs.empty() && manager._fightJobs.empty() && !manager._plan)
        return CommandFail(handler, "No pvptest job runs");

    if (manager._plan)
        manager._plan->StopRequested = true;

    for (std::unique_ptr<PvpTestArenaJob>& job : manager._jobs)
    {
        job->Abort("stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    for (std::unique_ptr<PvpTestFightJob>& job : manager._fightJobs)
    {
        job->Abort("stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    return true;
}

bool PvpTestMgr::HandlePlanStartCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        return CommandFail(handler, "A pvptest plan runs already (.playerbots pvptest plan status | stop)");

    std::unique_ptr<PvpTestPlan> plan = std::make_unique<PvpTestPlan>();
    std::string poolSpec = "random";
    bool seedGiven = false;
    uint32 requestedConcurrency = 1;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        size_t const equals = token.find('=');
        std::string const key = equals == std::string::npos ? "" : ToLower(token.substr(0, equals));
        std::string const value = equals == std::string::npos ? "" : token.substr(equals + 1);
        Optional<uint32> const number = Acore::StringTo<uint32>(value);
        if (key == "total" && number && *number >= 1 && *number <= MaxPlanTotal)
            plan->Total = *number;
        else if (key == "concurrency" && number && *number >= 1)
            requestedConcurrency = *number;
        else if (key == "seed" && number)
        {
            plan->SeedBase = *number;
            seedGiven = true;
        }
        else if (key == "pool" && !value.empty())
            poolSpec = value;
        else if (key == "map" && !value.empty())
            plan->MapKey = ToLower(value);
        else if (key == "skill" && !value.empty())
        {
            std::vector<std::string> const skills = Split(value, ':');
            std::string skillError = "skill is <hi>:<lo>";
            if (skills.size() != 2 || !ParseSkill(skills[0], plan->SkillHigh, skillError) ||
                !ParseSkill(skills[1], plan->SkillLow, skillError))
                return CommandFail(handler,
                                   Acore::StringFormat("Bad option '{}': {}. {}", token, skillError, PlanUsage));
        }
        else if (key == "tacticsa" || key == "tacticsb")
        {
            std::string tacticsError;
            if (!ParseTactics(value, key == "tacticsa" ? plan->TacticsA : plan->TacticsB, tacticsError))
                return CommandFail(handler, Acore::StringFormat("Bad option '{}': {}", token, tacticsError));
        }
        else if (key == "trace" && (value == "0" || value == "1"))
        {
            if (value == "1" && !sPlayerbotAIConfig.NaturalTraceConfig.Enable)
                return CommandFail(handler, "trace=1 needs Playerbots.Natural.Trace.Enable = 1");

            plan->Trace = value == "1";
        }
        else
            return CommandFail(handler, Acore::StringFormat("Bad option '{}'. {}", token, PlanUsage));
    }

    if (!plan->Total)
        return CommandFail(handler, PlanUsage);

    if (!seedGiven)
        plan->SeedBase = urand(1, std::numeric_limits<int32>::max());

    std::string error;
    PvpTestArenaParams scratch;
    scratch.Seed = plan->SeedBase;
    if (!ChooseMap(plan->MapKey, scratch, error))
        return CommandFail(handler, error);

    if (IsForcedGround(scratch.Map))
        return CommandFail(handler, "map=ws|ab is for single matches (.playerbots pvptest arena)");

    // The pool: "random", "teams:<team>;<team>;..." or "bots:<name>,<name>,..."
    size_t const colon = poolSpec.find(':');
    std::string const poolKind = ToLower(colon == std::string::npos ? poolSpec : poolSpec.substr(0, colon));
    std::string const poolList = colon == std::string::npos ? "" : poolSpec.substr(colon + 1);
    uint32 capacity = 0;
    if (poolKind == "random" && colon == std::string::npos)
    {
        // One query when the plan starts, none while it runs
        plan->Pool = PvpTestPool::Random;
        QueryResult result = CharacterDatabase.Query("SELECT guid FROM characters WHERE level = {}",
                                                     sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
        if (result)
        {
            do
            {
                ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>((*result)[0].Get<uint32>());
                std::string ignored;
                if (CheckBot(guid, ignored))
                    plan->Candidates.push_back(guid);
            } while (result->NextRow());
        }
    }
    else if (poolKind == "bots" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Bots;
        for (std::string name : Split(poolList, ','))
        {
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (guid.IsEmpty())
                return CommandFail(handler, Acore::StringFormat("No character named '{}'", name));

            if (!CheckBot(guid, error))
                return CommandFail(handler, error);

            if (std::find(plan->Candidates.begin(), plan->Candidates.end(), guid) == plan->Candidates.end())
                plan->Candidates.push_back(guid);
        }
    }
    else if (poolKind == "teams" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Teams;
        for (std::string const& spec : Split(poolList, ';'))
        {
            PvpTestSide team;
            if (spec.find(',') != std::string::npos || !ResolveSide(spec, scratch.ArenaType, team, error))
                return CommandFail(handler, error.empty() ? "A teams pool lists arena team names" : error);

            if (std::any_of(plan->Teams.begin(), plan->Teams.end(),
                            [&team](PvpTestSide const& other) { return other.Label == team.Label; }))
                return CommandFail(handler, Acore::StringFormat("Team '{}' is listed twice", team.Label));

            plan->Teams.push_back(std::move(team));
        }
    }
    else if (poolKind == "comps" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Comps;
        if (!ParseComps(poolList, scratch.ArenaType, plan->Comps, error))
            return CommandFail(handler, error);

        // Two queries when the plan starts, none while it runs
        LoadCompCandidates(*plan);
        handler->PSendSysMessage("Comps pool: {} maximum-level random bots with a class and spec to draw from",
                                 plan->CompCandidates.size());
    }
    else
        return CommandFail(handler, Acore::StringFormat("Bad pool '{}'. {}", poolSpec, PlanUsage));

    std::sort(plan->Candidates.begin(), plan->Candidates.end());
    if (plan->Pool == PvpTestPool::Teams)
        capacity = static_cast<uint32>(plan->Teams.size() / 2);
    else if (plan->Pool == PvpTestPool::Comps)
        capacity = MaxPlanConcurrency;  // a comp short of bots makes the plan wait, it is no reason to refuse it
    else
        capacity = static_cast<uint32>(plan->Candidates.size() / (2u * scratch.ArenaType));

    if (!capacity)
        return CommandFail(handler, Acore::StringFormat("The {} pool cannot fill one {}v{} match", PoolName(plan->Pool),
                                                        scratch.ArenaType, scratch.ArenaType));

    plan->Concurrency = std::min({requestedConcurrency, capacity, MaxPlanConcurrency});
    if (plan->Concurrency != requestedConcurrency)
        handler->PSendSysMessage("Concurrency {} is reduced to {} (the pool fits {} matches at once, the cap is {})",
                                 requestedConcurrency, plan->Concurrency, capacity, MaxPlanConcurrency);

    WorldSession* session = handler->GetSession();
    plan->Issuer = session && session->GetPlayer() ? session->GetPlayer()->GetGUID() : ObjectGuid::Empty;
    plan->Id = Acore::StringFormat("p-{}", GetEpochTime().count());
    manager._plan = std::move(plan);
    manager._planTickMs = TickIntervalMs;  // the first matches launch on the next tick
    handler->PSendSysMessage("{}", manager.DescribePlan());
    handler->SendSysMessage("Matches launch from the next tick; results in .playerbots pvptest plan status");
    return true;
}

bool PvpTestMgr::HandlePlanStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (!manager._plan)
    {
        handler->SendSysMessage("No pvptest plan runs");
        if (!manager._lastPlan.empty())
            handler->PSendSysMessage("Last plan: {}", manager._lastPlan);

        return true;
    }

    handler->SendSysMessage(manager.DescribePlan());
    for (std::unique_ptr<PvpTestArenaJob> const& job : manager._jobs)
    {
        if (!job->GetPlanId().empty())
            handler->SendSysMessage(job->Describe());
    }

    return true;
}

// Aborts the running matches of the plan (their records are written as stopped) and launches no more
bool PvpTestMgr::HandlePlanStopCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (!manager._plan)
        return CommandFail(handler, "No pvptest plan runs");

    manager._plan->StopRequested = true;
    for (std::unique_ptr<PvpTestArenaJob>& job : manager._jobs)
    {
        if (job->GetPlanId().empty())
            continue;

        job->Abort("plan stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    handler->SendSysMessage("The plan launches no more matches and ends when the running ones are torn down");
    return true;
}
