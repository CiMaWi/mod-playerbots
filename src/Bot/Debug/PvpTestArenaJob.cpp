/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTestArenaJob.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <sstream>
#include <unordered_map>

#include "AiFactory.h"
#include "AiObjectContext.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "BattlegroundRV.h"
#include "BgStartApply.h"
#include "BotProfileMgr.h"
#include "BotTactics.h"
#include "CharacterCache.h"
#include "DBCStores.h"
#include "EventLog.h"
#include "Group.h"
#include "GroupMgr.h"
#include "LabCopies.h"
#include "LadderMgr.h"
#include "Log.h"
#include "MatchLog.h"
#include "NaturalTrace.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTest.h"
#include "PvpTestConfig.h"
#include "RandomPlayerbotMgr.h"
#include "SidePlan.h"
#include "StringFormat.h"
#include "Tactics.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "Transport.h"
#include "Tune.h"
#include "Without.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using namespace PvpTestUtil;

namespace
{
constexpr uint32 AcceptFallbackMs = 15000;         // bots that have not entered by then get the accept packet sent
constexpr uint16 BattlefieldPortUnknown = 0x1F90;  // the constant the client sends, as in BGStatusAction
constexpr uint8 BattlefieldPortAccept = 1;
constexpr uint32 StartLandingMs = 10000;  // a set state waits no longer for a bot that does not land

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

std::string DescribeSide(PvpTestSide const& side)
{
    std::string names;
    for (std::string const& name : side.Names)
        names += names.empty() ? name : ", " + name;

    return Acore::StringFormat("{} [{}]", side.Label, names);
}
}  // namespace

bool ResolveSide(std::string const& spec, uint8 arenaType, PvpTestLevels const& levels, PvpTestSide& side,
                 std::string& error)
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

    for (ObjectGuid const& guid : side.Members)
    {
        if (!CheckBot(guid, levels, error))
            return false;

        side.Names.push_back(sCharacterCache->GetCharacterCacheByGuid(guid)->Name);
    }

    side.LoginRequested.assign(side.Members.size(), false);
    return true;
}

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
            error = Acore::StringFormat("Unknown map '{}' (na, be, rl, ds, rv, ws, ab, ey, random)", key);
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

        std::optional<std::string> const& forcedTune = index == 0 ? _params.TuneA : _params.TuneB;
        Tune::TuneSet tune;
        std::string tuneError;
        if (forcedTune && Tune::Parse(*forcedTune, tune, tuneError))
        {
            sideRecord.ForcedTune = Tune::Format(tune);
            if (!tune.Empty())
                _tune[index] = std::make_shared<Tune::TuneSet const>(tune);
        }

        std::optional<std::string> const& forcedWithout = index == 0 ? _params.WithoutA : _params.WithoutB;
        Without::Set without;
        std::string withoutError;
        if (forcedWithout && AiObjectContext::ParseWithout(*forcedWithout, without, withoutError))
        {
            sideRecord.ForcedWithout = without.Empty() ? "none" : without.text;
            if (!without.Empty())
                _without[index] = std::make_shared<Without::Set const>(std::move(without));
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
    if (!ResolveSide(params.SideA, params.ArenaType, params.Levels, sideA, error) ||
        !ResolveSide(params.SideB, params.ArenaType, params.Levels, sideB, error))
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
    bool const monitored = _stage == Stage::Monitor;
    if (monitored)
    {
        if (Battleground* arena = sBattlegroundMgr->GetBattleground(_instanceId, _bgTypeId))
            CaptureScores(arena);

        _result.FightMs = _fightStarted ? _totalMs - _fightStartMs : 0;
    }

    // VT6: no arena end reads a stopped match, so it is read live
    if (monitored)
    {
        for (PvpTestSideRecord& sideRecord : _record.Sides)
        {
            for (PvpTestBotRecord& bot : sideRecord.Bots)
            {
                ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(bot.Guid);
                Player const* player = ObjectAccessor::FindConnectedPlayer(guid);
                if (player && player->InBattleground())
                    PvpTestReadEndState(bot, player);
            }
        }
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
    if (_fightStarted && _stage == Stage::Monitor)
        ++_fightTicks;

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

    // A bot in the world before its AI is made (a cold login) is not ready yet: the gather's deadline names it if the
    // AI never comes (CF20b: whole pairs failed at once here)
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
    MatchLog::Claim(arena->GetInstanceID(), _record.MatchId, _params.Trace);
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
// What a match gives a bot of a side travels as one order, taken on the bot's map thread at its next update
void PostSideOrder(PlayerbotAI* botAI, TravelOrder order)
{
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
        // G0c, CF.335, VT5b: the side's tactic set and settings, posted as the test constraint row tactics until the
        // tear-down
        uint32 const forcedMask = _record.Sides[index].ForcedTacticMask.value_or(0);
        std::shared_ptr<Tune::TuneSet const> const& tune = _tune[index];
        std::shared_ptr<Without::Set const> const& without = _without[index];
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
                TravelOrder order;
                if (forcedSkill)
                {
                    order.skill.emplace(forcedSkill, 0);
                    _skillsApplied = true;
                }

                if (forcedMask || tune || without)
                {
                    order.on = TestConstraints::TACTICS;
                    order.tactics = forcedMask;
                    order.tune = tune;
                    order.without = without;
                }

                if (order.on || order.skill)
                    PostSideOrder(botAI, std::move(order));

                bot.GearScore = botAI->GetEquipGearScore(player);
                // The posted skill is not the bot's yet
                if (uint8 const skill = forcedSkill ? forcedSkill : botAI->GetPvpSkill())
                    bot.Skill = skill;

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

// On at the gates, for a bot that does not count yet (CaptureRoster zeroed the counters); off when the match is torn
// down
void PvpTestArenaJob::SetCounting(bool on)
{
    for (ObjectGuid const& guid : AllMembers())
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        // VT6: at the gates a bot that already counts (since CaptureRoster) keeps what the preparation counted
        if (botAI && !(on && botAI->IsPvpTestCounting()))
            botAI->SetPvpTestCounting(on);
    }
}

// The battleground's score map dies with the battleground, and a bot that leaves takes its score entry along, so this
// runs on every slow tick while the fight is on and again when the winner is first seen. It only ever fills in: a bot
// whose entry is already gone keeps the values of the last snapshot. A bot that never had a score entry never entered
// the arena; its scores stay zero. The deaths and the end state (VT6) come from the bot itself, so they do not need
// the entry.
void PvpTestArenaJob::CaptureScores(Battleground const* arena)
{
    if (IsForcedGround(_bgTypeId))
        _record.Score = {arena->GetTeamScore(TEAM_ALLIANCE), arena->GetTeamScore(TEAM_HORDE)};

    auto const* scores = arena->GetPlayerScores();
    for (PvpTestSideRecord& sideRecord : _record.Sides)
    {
        for (PvpTestBotRecord& bot : sideRecord.Bots)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(bot.Guid));
            PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
            if (botAI && _fightStarted)
                PvpTestTakeEndFacts(bot, botAI->GetPvpTestCounters(), _totalMs - _fightStartMs);

            auto const itr = scores->find(bot.Guid);
            if (itr == scores->end() || !itr->second)
                continue;

            bot.Entered = true;
            bot.Damage = itr->second->GetDamageDone();
            bot.Healing = itr->second->GetHealingDone();
            bot.KillingBlows = itr->second->GetKillingBlows();
            bot.Deaths = itr->second->GetDeaths();
            bot.HonorableKills = itr->second->GetHonorableKills();

            if (botAI)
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
    record.TickMs = PvpTestRecordRules::MeanTickMs(_result.FightMs, _fightTicks);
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

// VT15b: the bots go to their places, then the match is set; what it shows then goes into the record
void PvpTestArenaJob::UpdateStart(Battleground* bg)
{
    BgStart::State const& state = *_params.Start;
    BgStart::Rosters const rosters = {_sideA.Members, _sideB.Members};
    if (!_startSent)
    {
        _startSent = true;
        BgStart::SendBots(state, rosters);
        return;
    }

    if (!BgStart::HaveLanded(state, rosters) && _totalMs - _fightStartMs < StartLandingMs)
        return;

    _startSet = true;
    BgStart::SetMatch(state, rosters, bg);
    _record.Start = BgStart::Describe(bg);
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

    if (status == STATUS_IN_PROGRESS && _params.Start && !_startSet)
        UpdateStart(arena);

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
        bool const raised =
            moving && pillar->GetGoState() == GO_STATE_ACTIVE && moving->GetPathProgress() >= moving->GetPauseTime();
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
            TravelOrder order;
            order.skill.emplace(profile ? profile->Skill : 0, profile ? BotProfileMgr::FirstRoll(*profile) : 0);
            PostSideOrder(botAI, std::move(order));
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
    // CF.335: the sides' tactics rows, with their settings, end with the match
    for (size_t index = 0; index < _record.Sides.size(); ++index)
    {
        PvpTestSideRecord const& side = _record.Sides[index];
        if (!side.ForcedTacticMask.value_or(0) && !_tune[index] && !_without[index])
            continue;

        for (PvpTestBotRecord const& bot : side.Bots)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(bot.Guid));
            if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
            {
                TravelOrder order;
                order.off = TestConstraints::TACTICS;
                PostSideOrder(botAI, std::move(order));
            }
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
