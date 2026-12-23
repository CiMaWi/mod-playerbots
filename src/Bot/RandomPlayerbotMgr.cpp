/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RandomPlayerbotMgr.h"

#include <algorithm>
#include <array>
#include <boost/thread/thread.hpp>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "AiFactory.h"
#include "ArenaOnlyConfig.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BotEventCacheRules.h"
#include "BotKind.h"
#include "Cell.h"
#include "CellImpl.h"
#include "ChannelMgr.h"
#include "Chat.h"
#include "Common.h"
#include "DBCStores.h"
#include "DBCStructure.h"
#include "DatabaseEnv.h"
#include "DeathKnightStartRules.h"
#include "Define.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "FleeManager.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupPurposeMgr.h"
#include "JsonUtils.h"
#include "LFGMgr.h"
#include "LadderMgr.h"
#include "LifecycleRules.h"
#include "LoadoutGrantRules.h"
#include "LoadoutRules.h"
#include "LoadoutStore.h"
#include "LoadoutSwap.h"
#include "LoneKeys.h"
#include "MapMgr.h"
#include "NewRpgInfo.h"
#include "NewRpgStrategy.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotOperations.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "Population.h"
#include "PopulationPolicy.h"
#include "Position.h"
#include "PvpFlag.h"
#include "PvpTest.h"
#include "PvpTestFight.h"
#include "RaceMgr.h"
#include "Random.h"
#include "RandomPlayerbotFactory.h"
#include "ReachCounter.h"
#include "ReachRule.h"
#include "RpgNavMeshSnap.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "SidePlan.h"
#include "StallLog.h"
#include "StarterMgr.h"
#include "StringConvert.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "Tokenize.h"
#include "Transport.h"
#include "TravelMgr.h"
#include "Unit.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldSessionMgr.h"
#include "WorldTravelConfig.h"
#include "WorldTravelRules.h"

struct GuidClassRaceInfo
{
    ObjectGuid::LowType guid;
    uint32 rClass;
    uint32 rRace;
};

void PrintStatsThread() { sRandomPlayerbotMgr.PrintStats(); }

void activatePrintStatsThread()
{
    boost::thread t(PrintStatsThread);
    t.detach();
}

void CheckBgQueueThread() { sRandomPlayerbotMgr.CheckBgQueue(); }

void activateCheckBgQueueThread()
{
    boost::thread t(CheckBgQueueThread);
    t.detach();
}

void CheckLfgQueueThread() { sRandomPlayerbotMgr.CheckLfgQueue(); }

void activateCheckLfgQueueThread()
{
    boost::thread t(CheckLfgQueueThread);
    t.detach();
}

void CheckPlayersThread() { sRandomPlayerbotMgr.CheckPlayers(); }

void activateCheckPlayersThread()
{
    boost::thread t(CheckPlayersThread);
    t.detach();
}

class botPIDImpl
{
public:
    botPIDImpl(double dt, double max, double min, double Kp, double Ki, double Kd);
    ~botPIDImpl();
    double calculate(double setpoint, double pv);
    void adjust(double Kp, double Ki, double Kd)
    {
        _Kp = Kp;
        _Ki = Ki;
        _Kd = Kd;
    }
    void reset() { _integral = 0; }

private:
    double _dt;
    double _max;
    double _min;
    double _Kp;
    double _Ki;
    double _Kd;
    double _pre_error;
    double _integral;
};

botPID::botPID(double dt, double max, double min, double Kp, double Ki, double Kd)
{
    pimpl = new botPIDImpl(dt, max, min, Kp, Ki, Kd);
}
void botPID::adjust(double Kp, double Ki, double Kd) { pimpl->adjust(Kp, Ki, Kd); }
void botPID::reset() { pimpl->reset(); }
double botPID::calculate(double setpoint, double pv) { return pimpl->calculate(setpoint, pv); }
botPID::~botPID() { delete pimpl; }

/**
 * Implementation
 */
botPIDImpl::botPIDImpl(double dt, double max, double min, double Kp, double Ki, double Kd)
    : _dt(dt), _max(max), _min(min), _Kp(Kp), _Ki(Ki), _Kd(Kd), _pre_error(0), _integral(0)
{
}

double botPIDImpl::calculate(double setpoint, double pv)
{
    // Calculate error
    double error = setpoint - pv;

    // Proportional term
    double Pout = _Kp * error;

    // Integral term
    _integral += error * _dt;
    double Iout = _Ki * _integral;

    // Derivative term
    double derivative = (error - _pre_error) / _dt;
    double Dout = _Kd * derivative;

    // Calculate total output
    double output = Pout + Iout + Dout;

    // Restrict to max/min
    if (output > _max)
    {
        output = _max;
        _integral -= error * _dt;  // Stop integral buildup at max
    }
    else if (output < _min)
    {
        output = _min;
        _integral -= error * _dt;  // Stop integral buildup at min
    }

    // Save error to previous error
    _pre_error = error;

    return output;
}

botPIDImpl::~botPIDImpl() {}

uint32 RandomPlayerbotMgr::GetMaxAllowedBotCount()
{
    uint32 const count = GetEventValue(0, "bot_count");
    // Ladder arena role: only the hosted roster bots log in, so they are the cap
    LadderMgr const& ladder = LadderMgr::Instance();
    return ladder.IsHostedOnly() ? std::min(count, ladder.GetHostedBotCount()) : count;
}

void RandomPlayerbotMgr::LogPlayerLocation()
{
    activeBots = 0;

    try
    {
        sPlayerbotAIConfig.OpenLog("player_location.csv", "w");

        if (sPlayerbotAIConfig.RandomBotAutologin)
        {
            for (auto i : GetAllBots())
            {
                Player* bot = i.second;
                if (!bot)
                    continue;

                std::ostringstream out;
                out << sPlayerbotAIConfig.GetTimestampStr() << "+00,";
                out << "RND"
                    << ",";
                out << bot->GetName() << ",";
                out << std::fixed << std::setprecision(2);
                WorldPosition(bot).printWKT(out);
                out << bot->GetOrientation() << ",";
                out << std::to_string(bot->getRace()) << ",";
                out << std::to_string(bot->getClass()) << ",";
                out << bot->GetMapId() << ",";
                out << bot->GetLevel() << ",";
                out << bot->GetHealth() << ",";
                out << bot->GetPowerPct(bot->getPowerType()) << ",";
                out << bot->GetMoney() << ",";

                if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
                {
                    out << std::to_string(uint8(botAI->GetGrouperType())) << ",";
                    out << std::to_string(uint8(botAI->GetGuilderType())) << ",";
                    out << (botAI->AllowActivity(ALL_ACTIVITY) ? "active" : "inactive") << ",";
                    out << (botAI->IsActive() ? "active" : "delay") << ",";
                    out << botAI->HandleRemoteCommand("state") << ",";

                    if (botAI->AllowActivity(ALL_ACTIVITY))
                        activeBots++;
                }
                else
                {
                    out << 0 << "," << 0 << ",err,err,err,";
                }

                out << (bot->IsInCombat() ? "combat" : "safe") << ",";
                out << (bot->isDead() ? (bot->GetCorpse() ? "ghost" : "dead") : "alive");

                sPlayerbotAIConfig.Log("player_location.csv", out.str().c_str());
            }

            for (auto i : GetPlayers())
            {
                Player* bot = i;
                if (!bot)
                    continue;

                std::ostringstream out;
                out << sPlayerbotAIConfig.GetTimestampStr() << "+00,";
                out << "PLR"
                    << ",";
                out << bot->GetName() << ",";
                out << std::fixed << std::setprecision(2);
                WorldPosition(bot).printWKT(out);
                out << bot->GetOrientation() << ",";
                out << std::to_string(bot->getRace()) << ",";
                out << std::to_string(bot->getClass()) << ",";
                out << bot->GetMapId() << ",";
                out << bot->GetLevel() << ",";
                out << bot->GetHealth() << ",";
                out << bot->GetPowerPct(bot->getPowerType()) << ",";
                out << bot->GetMoney() << ",";

                if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
                {
                    out << std::to_string(uint8(botAI->GetGrouperType())) << ",";
                    out << std::to_string(uint8(botAI->GetGuilderType())) << ",";
                    out << (botAI->AllowActivity(ALL_ACTIVITY) ? "active" : "inactive") << ",";
                    out << (botAI->IsActive() ? "active" : "delay") << ",";
                    out << botAI->HandleRemoteCommand("state") << ",";

                    if (botAI->AllowActivity(ALL_ACTIVITY))
                        activeBots++;
                }
                else
                {
                    out << 0 << "," << 0 << ",player,player,player,";
                }

                out << (bot->IsInCombat() ? "combat" : "safe") << ",";
                out << (bot->isDead() ? (bot->GetCorpse() ? "ghost" : "dead") : "alive");

                sPlayerbotAIConfig.Log("player_location.csv", out.str().c_str());
            }
        }
    }
    catch (...)
    {
        return;
        // This is to prevent some thread-unsafeness. Crashes would happen if bots get added or removed.
        // We really don't care here. Just skip a log. Making this thread-safe is not worth the effort.
    }
}

void RandomPlayerbotMgr::UpdateAIInternal(uint32 /*elapsed*/, bool /*minimal*/)
{
    if (totalPmo)
        totalPmo->finish();

    totalPmo = sPerfMonitor.start(PERF_MON_TOTAL, "RandomPlayerbotMgr::FullTick");

    // No stall is written during startup and the first logins (StallLog.h)
    StallLog::SetRamp(sPlayerbotAIConfig.RandomBotAutologin && sPlayerbotAIConfig.Enabled && _isBotInitializing);

    if (!sPlayerbotAIConfig.RandomBotAutologin || !sPlayerbotAIConfig.Enabled)
        return;

    // The tick's named parts: a slow tick names the longest (StallLog.h)
    if (sPlayerbotAIConfig.RandomBotConcentrateInPlayerZone)
    {
        PerfMonitorScope const zonesScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr zones"));
        UpdatePlayerZones();
    }

    /*if (sPlayerbotAIConfig.enablePrototypePerformanceDiff)
    {
        LOG_INFO("playerbots", "---------------------------------------");
        LOG_INFO("playerbots",
                 "PROTOTYPE: Playerbot performance enhancements are active. Issues and instability may occur.");
        LOG_INFO("playerbots", "---------------------------------------");
        ScaleBotActivity();
    }*/

    PerfMonitorOperation* part = sPerfMonitor.start(PERF_MON_TOTAL, "RandomPlayerbotMgr count");
    uint32 maxAllowedBotCount = GetEventValue(0, "bot_count");

    // Trackers reset is needed to enforce count mode changes done by a live config reload.
    if (sPlayerbotAIConfig.RandomBotCountMode != _rolledCountMode)
    {
        _rolledCountMode = sPlayerbotAIConfig.RandomBotCountMode;
        _botCountRolled = false;
        _nextScheduledCountUpdate = 0;
    }

    // A live config reload can move Min/MaxRandomBots past the held count, which forces a re-roll.
    bool countOutOfRange =
        maxAllowedBotCount < sPlayerbotAIConfig.MinRandomBots || maxAllowedBotCount > sPlayerbotAIConfig.MaxRandomBots;

    switch (sPlayerbotAIConfig.RandomBotCountMode)
    {
        case 1:
            // Mode 1 (variable): roll a count at server start and re-roll it every RandomBotCountChangeMin/MaxInterval.
            // The start roll is forced, in case there's a stale count from another mode.
            if (!_botCountRolled || !maxAllowedBotCount || countOutOfRange)
            {
                maxAllowedBotCount = urand(sPlayerbotAIConfig.MinRandomBots, sPlayerbotAIConfig.MaxRandomBots);
                SetEventValue(0, "bot_count", maxAllowedBotCount,
                              urand(sPlayerbotAIConfig.RandomBotCountChangeMinInterval,
                                    sPlayerbotAIConfig.RandomBotCountChangeMaxInterval));
                _botCountRolled = true;
            }
            break;
        case 2:
        {
            // Mode 2 (scheduled): population count is set according to a schedule from GetScheduledBotCount, that
            // changes on a fixed timing, every RandomBotCountChangeMinInterval.
            time_t now = GameTime::GetGameTime().count();
            if (now >= _nextScheduledCountUpdate)
            {
                maxAllowedBotCount = GetScheduledBotCount();
                SetEventValue(0, "bot_count", maxAllowedBotCount, DAY);
                _nextScheduledCountUpdate = now + sPlayerbotAIConfig.RandomBotCountChangeMinInterval;
            }
            break;
        }
        default:
            // Mode 0 (static): roll a count once at server start and hold it for the whole run.
            if (!_botCountRolled || countOutOfRange)
            {
                maxAllowedBotCount = urand(sPlayerbotAIConfig.MinRandomBots, sPlayerbotAIConfig.MaxRandomBots);
                SetEventValue(0, "bot_count", maxAllowedBotCount, YEAR);
                _botCountRolled = true;
            }
            break;
    }

    if (LadderMgr::Instance().IsHostedOnly())
        maxAllowedBotCount = GetMaxAllowedBotCount();

    if (part)
        part->finish();

    {
        PerfMonitorScope const botsScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr bots"));
        GetBots();
    }

    // Playerbots.Population.Rotation: by schedule, online bots make way for offline ones of their faction
    if (Population::IsRotation())
    {
        PerfMonitorScope const rotationScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr rotation"));
        for (PopulationPolicy::RotationSwap const& swap :
             Population::RotationTick(rndBotTypeAccounts, currentBots, maxAllowedBotCount))
        {
            SetEventValue(swap.out, "add", 0, 0);
            currentBots.erase(swap.out);
            ObjectGuid const outGuid = ObjectGuid::Create<HighGuid::Player>(swap.out);
            if (GetPlayerBot(outGuid))
                LogoutRandomBot(outGuid, "rotation");

            if (!swap.in)
                continue;

            SetEventValue(swap.in, "add", 1, YEAR);
            currentBots.insert(swap.in);
        }
    }

    // Playerbots.Population.Retire: never-met bots of over-target ranges are deleted (rate limited; returns at once
    // while off and no query is in flight)
    if (!LadderMgr::Instance().IsHostedOnly())
    {
        PerfMonitorScope const retireScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr retire"));
        Population::RetireTick(currentBots);
    }

    // Copied deliberately: ProcessBot() erases from currentBots while this is
    // being iterated below, so the loops must run over a snapshot.
    std::unordered_set<uint32> availableBots = currentBots;
    uint32 availableBotCount = availableBots.size();
    uint32 onlineBotCount = playerBots.size();

    uint32 onlineBotFocus = 75;
    if (onlineBotCount < (uint32)(sPlayerbotAIConfig.MinRandomBots * 90 / 100))
        onlineBotFocus = 25;

    // only keep updating till initializing time has completed,
    // which prevents unneeded expensive GameTime calls.
    if (_isBotInitializing)
    {
        _isBotInitializing = GameTime::GetUptime().count() < sPlayerbotAIConfig.MaxRandomBots * (0.11 + 0.4);
    }

    uint32 updateIntervalTurboBoost = _isBotInitializing ? 1 : sPlayerbotAIConfig.RandomBotUpdateInterval;
    SetNextCheckDelay(updateIntervalTurboBoost * (onlineBotFocus + 25) * 10);

    // A stall scope keeps the row: the parts below name a slow tick (StallLog.h)
    char const* const tickName =
        onlineBotCount < maxAllowedBotCount ? "RandomPlayerbotMgr::Login" : "RandomPlayerbotMgr::UpdateAIInternal";
    StallScope const tickScope(tickName, sPerfMonitor.acquire(PERF_MON_TOTAL, tickName));

    bool realPlayerIsLogged = false;
    part = sPerfMonitor.start(PERF_MON_TOTAL, "RandomPlayerbotMgr add");
    if (sPlayerbotAIConfig.DisabledWithoutRealPlayer)
    {
        if (sWorldSessionMgr->GetActiveAndQueuedSessionCount() > 0)
        {
            RealPlayerLastTimeSeen = GetEpochTime().count();
            realPlayerIsLogged = true;

            if (DelayLoginBotsTimer == 0)
            {
                DelayLoginBotsTimer = GetEpochTime().count() + sPlayerbotAIConfig.DisabledWithoutRealPlayerLoginDelay;
            }
        }
        else
        {
            if (DelayLoginBotsTimer)
            {
                DelayLoginBotsTimer = 0;
            }

            if (RealPlayerLastTimeSeen != 0 && onlineBotCount > 0 &&
                GetEpochTime().count() >
                    RealPlayerLastTimeSeen + sPlayerbotAIConfig.DisabledWithoutRealPlayerLogoutDelay)
            {
                LogoutAllBots();
                LOG_INFO("playerbots", "Logout all bots due no real player session.");
            }
        }

        if (availableBotCount < maxAllowedBotCount &&
            (sPlayerbotAIConfig.DisabledWithoutRealPlayer == false ||
             (realPlayerIsLogged && DelayLoginBotsTimer != 0 && GetEpochTime().count() >= DelayLoginBotsTimer)))
        {
            AddRandomBots();
        }
    }
    else if (availableBotCount < maxAllowedBotCount)
    {
        AddRandomBots();
    }

    if (part)
        part->finish();

    // If the randombot population requires a trim this cycle, it is not executed when DisabledWithoutRealPlayer is
    // enabled and there are no real players logged-in. In that case, DisabledWithoutRealPlayer handles logouts.
    if (availableBotCount > maxAllowedBotCount &&
        (!sPlayerbotAIConfig.DisabledWithoutRealPlayer || realPlayerIsLogged))
    {
        PerfMonitorScope const removeScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr remove"));
        RemoveRandomBots();
    }

    part = sPerfMonitor.start(PERF_MON_TOTAL, "RandomPlayerbotMgr checks");
    if (sPlayerbotAIConfig.SyncLevelWithPlayers && !players.empty())
    {
        if (GetEpochTime().count() > (PlayersCheckTimer + 60))
            sRandomPlayerbotMgr.CheckPlayers();
    }

    if (sPlayerbotAIConfig.RandomBotJoinBG /* && !players.empty()*/)
    {
        if (GetEpochTime().count() > (BgCheckTimer + 35))
            sRandomPlayerbotMgr.CheckBgQueue();
    }

    if (sPlayerbotAIConfig.RandomBotJoinLfg /* && !players.empty()*/)
    {
        if (GetEpochTime().count() > (LfgCheckTimer + 30))
            sRandomPlayerbotMgr.CheckLfgQueue();
    }

    if (part)
        part->finish();

    if (sPlayerbotAIConfig.RandomBotAutologin && sPlayerbotAIConfig.RandomBotPrintStatsInterval &&
        GetEpochTime().count() > (printStatsTimer + sPlayerbotAIConfig.RandomBotPrintStatsInterval))
    {
        if (!printStatsTimer)
        {
            printStatsTimer = GetEpochTime().count();
        }
        else
        {
            PerfMonitorScope const statsScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr stats"));
            sRandomPlayerbotMgr.PrintStats();
            // activatePrintStatsThread();
        }
    }
    uint32 updateBots = sPlayerbotAIConfig.RandomBotsPerInterval * onlineBotFocus / 100;
    uint32 maxNewBots =
        onlineBotCount < maxAllowedBotCount &&
                (sPlayerbotAIConfig.DisabledWithoutRealPlayer == false ||
                 (realPlayerIsLogged && DelayLoginBotsTimer != 0 && GetEpochTime().count() >= DelayLoginBotsTimer))
            ? maxAllowedBotCount - onlineBotCount
            : 0;
    uint32 loginBots = std::min(sPlayerbotAIConfig.RandomBotsPerInterval - updateBots, maxNewBots);

    if (!availableBots.empty())
    {
        // Update bots
        {
            PerfMonitorScope const updateScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr update bots"));
            for (auto bot : availableBots)
            {
                if (!GetPlayerBot(bot))
                    continue;

                if (ProcessBot(bot))
                {
                    updateBots--;
                }

                if (!updateBots)
                    break;
            }
        }

        if (loginBots && botLoading.empty())
        {
            PerfMonitorScope const loginScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "RandomPlayerbotMgr login bots"));
            loginBots += updateBots;
            loginBots = std::min(loginBots, maxNewBots);

            LOG_DEBUG("playerbots", "{} new bots prepared to login", loginBots);

            // Log in bots
            for (auto bot : availableBots)
            {
                if (GetPlayerBot(bot))
                    continue;

                if (ProcessBot(bot))
                {
                    loginBots--;
                }

                if (!loginBots)
                    break;
            }

            DelayLoginBotsTimer = 0;
        }
    }

    if (sPlayerbotAIConfig.HasLog("player_location.csv"))
    {
        LogPlayerLocation();
    }
}

// void RandomPlayerbotMgr::ScaleBotActivity()
//{
//     float activityPercentage = getActivityPercentage();
//
//     // if (activityPercentage >= 100.0f || activityPercentage <= 0.0f) pid.reset(); //Stop integer buildup during
//     // max/min activity
//
//     //    % increase/decrease                   wanted diff                                         , avg diff
//     float activityPercentageMod = pid.calculate(
//         sRandomPlayerbotMgr.GetPlayers().empty() ? sPlayerbotAIConfig.diffEmpty :
//         sPlayerbotAIConfig.diffWithPlayer, sWorldUpdateTime.GetAverageUpdateTime());
//
//     activityPercentage = activityPercentageMod + 50;
//
//     // Cap the percentage between 0 and 100.
//     activityPercentage = std::max(0.0f, std::min(100.0f, activityPercentage));
//
//     setActivityPercentage(activityPercentage);
// }

// Assigns accounts as RNDbot accounts (type 1) based on MaxRandomBots, and assigns accounts as AddClass
// accounts (type 2) based AddClassAccountPoolSize. Type 1 and 2 assignments are permenant, unless MaxRandomBots
// or AddClassAccountPoolSize are set to 0. If so, their associated accounts will be unassigned (type 0)
void RandomPlayerbotMgr::AssignAccountTypes()
{
    LOG_INFO("playerbots", "Assigning account types for random bot accounts...");

    // Clear existing filtered lists
    rndBotTypeAccounts.clear();
    addClassTypeAccounts.clear();

    // First, get ALL randombot accounts from the database
    std::vector<uint32> allRandomBotAccounts;
    QueryResult allAccounts = LoginDatabase.Query(
        "SELECT id FROM account WHERE username LIKE '{}%%' ORDER BY id",
        sPlayerbotAIConfig.RandomBotAccountPrefix.c_str());

    if (allAccounts)
    {
        do
        {
            Field* fields = allAccounts->Fetch();
            uint32 accountId = fields[0].Get<uint32>();
            allRandomBotAccounts.push_back(accountId);
        } while (allAccounts->NextRow());
    }

    LOG_INFO("playerbots", "Found {} total randombot accounts in database", allRandomBotAccounts.size());

    // Check existing assignments
    PlayerbotsDatabasePreparedStatement* assignmentsStmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE);
    PreparedQueryResult existingAssignments = PlayerbotsDatabase.Query(assignmentsStmt);
    std::map<uint32, uint8> currentAssignments;

    if (existingAssignments)
    {
        do
        {
            Field* fields = existingAssignments->Fetch();
            uint32 accountId = fields[0].Get<uint32>();
            uint8 accountType = fields[1].Get<uint8>();
            currentAssignments[accountId] = accountType;
        } while (existingAssignments->NextRow());
    }

    // Mark ALL randombot accounts as unassigned if not already assigned
    for (uint32 accountId : allRandomBotAccounts)
    {
        if (currentAssignments.find(accountId) == currentAssignments.end())
        {
            PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_ACCOUNT_TYPE);
            stmt->SetData(0, accountId);
            stmt->SetData(1, uint8(0));
            PlayerbotsDatabase.DirectExecute(stmt);
            currentAssignments[accountId] = 0;
        }
    }

    // Assign only accounts the factory covered this start: other realms sharing the login database have bot accounts
    // that hold no characters here
    std::unordered_set<uint32> const factoryAccounts(sPlayerbotAIConfig.RandomBotAccounts.begin(),
                                                     sPlayerbotAIConfig.RandomBotAccounts.end());
    std::vector<uint32> assignableAccounts;
    for (uint32 accountId : allRandomBotAccounts)
        if (factoryAccounts.count(accountId))
            assignableAccounts.push_back(accountId);

    // Calculate needed RNDbot accounts
    uint32 neededRndBotAccounts = 0;
    if (sPlayerbotAIConfig.MaxRandomBots > 0)
    {
        int divisor = RandomPlayerbotFactory::CalculateAvailableCharsPerAccount();
        int maxBots = sPlayerbotAIConfig.MaxRandomBots;

        // Playerbots.Population.Rotation: accounts for the whole roster, above the online cap (with spare slots for a
        // resize when the refill is capped)
        maxBots = static_cast<int>(Population::RosterAccountBotCount(static_cast<uint32>(maxBots)));

        // Calculate base accounts needed for RNDbots, ensuring round up for maxBots not cleanly divisible by the divisor
        neededRndBotAccounts = (maxBots + divisor - 1) / divisor;
    }

    // Count existing assigned accounts
    uint32 existingRndBotAccounts = 0;
    uint32 existingAddClassAccounts = 0;

    for (auto const& [accountId, accountType] : currentAssignments)
    {
        if (accountType == 1)
            existingRndBotAccounts++;
        else if (accountType == 2)
            existingAddClassAccounts++;
    }

    // Assign RNDbot accounts from lowest position if needed
    if (existingRndBotAccounts < neededRndBotAccounts)
    {
        uint32 toAssign = neededRndBotAccounts - existingRndBotAccounts;
        uint32 assigned = 0;

        for (uint32 i = 0; i < assignableAccounts.size() && assigned < toAssign; i++)
        {
            uint32 accountId = assignableAccounts[i];
            if (currentAssignments[accountId] == 0) // Unassigned
            {
                PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE);
                stmt->SetData(0, uint8(1));
                stmt->SetData(1, accountId);
                PlayerbotsDatabase.DirectExecute(stmt);
                currentAssignments[accountId] = 1;
                assigned++;
            }
        }

        if (assigned < toAssign)
            LOG_ERROR("playerbots", "Not enough unassigned accounts to fulfill RNDbot requirements. Need {} more accounts.", toAssign - assigned);
    }

    // Assign AddClass accounts from highest position if needed
    uint32 neededAddClassAccounts = sPlayerbotAIConfig.AddClassAccountPoolSize;

    if (existingAddClassAccounts < neededAddClassAccounts)
    {
        uint32 toAssign = neededAddClassAccounts - existingAddClassAccounts;
        uint32 assigned = 0;

        for (size_t idx = assignableAccounts.size(); idx-- > 0 && assigned < toAssign;)
        {
            uint32 accountId = assignableAccounts[idx];
            if (currentAssignments[accountId] == 0) // Unassigned
            {
                PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE);
                stmt->SetData(0, uint8(2));
                stmt->SetData(1, accountId);
                PlayerbotsDatabase.DirectExecute(stmt);
                currentAssignments[accountId] = 2;
                assigned++;
            }
        }

        if (assigned < toAssign)
            LOG_ERROR("playerbots", "Not enough unassigned accounts to fulfill AddClass requirements. Need {} more accounts.", toAssign - assigned);
    }

    // Populate filtered account lists with ALL accounts of each type
    for (auto const& [accountId, accountType] : currentAssignments)
    {
        if (accountType == 1)
            rndBotTypeAccounts.push_back(accountId);
        else if (accountType == 2)
            addClassTypeAccounts.push_back(accountId);
    }

    LOG_INFO("playerbots", "Account type assignment complete: {} RNDbot accounts, {} AddClass accounts, {} unassigned",
             rndBotTypeAccounts.size(), addClassTypeAccounts.size(),
             currentAssignments.size() - rndBotTypeAccounts.size() - addClassTypeAccounts.size());
}

// A synchronous query, kept for mod-ale's Lua binding only: the module's own code asks IsAddClassAccount
bool RandomPlayerbotMgr::IsAccountType(uint32 accountId, uint8 accountType)
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE_BY_ACCOUNT_AND_TYPE);
    stmt->SetData(0, accountId);
    stmt->SetData(1, accountType);
    return PlayerbotsDatabase.Query(stmt) != nullptr;
}

bool RandomPlayerbotMgr::IsAddClassAccount(uint32 accountId) const
{
    return std::find(addClassTypeAccounts.begin(), addClassTypeAccounts.end(), accountId) !=
           addClassTypeAccounts.end();
}

// Logs-in bots in 4 phases. Phase 1 logs Alliance bots up to how much is expected according to the faction ratio,
// and Phase 2 logs-in the remainder Horde bots to reach the total maxAllowedBotCount. If maxAllowedBotCount is not
// reached after Phase 2, the function goes back to log-in Alliance bots and reach maxAllowedBotCount. This is done
// because not every account is guaranteed 5A/5H bots, so the true ratio might be skewed by a few percentages.
// Finally, Phase 4 is reached if and only if the value of RandomBotAccountCount is lower than it should.
uint32 RandomPlayerbotMgr::AddRandomBots()
{
    // Ladder arena role: the hosted roster bots, not a random pick among every random bot character
    if (LadderMgr::Instance().IsHostedOnly())
    {
        LadderMgr::Instance().LoginHosted();
        return 0;
    }

    uint32 maxAllowedBotCount = GetEventValue(0, "bot_count");
    static time_t missingBotsTimer = 0;

    if (currentBots.size() < maxAllowedBotCount)
    {
        // Calculate how many bots to add
        maxAllowedBotCount -= currentBots.size();
        maxAllowedBotCount = std::min(sPlayerbotAIConfig.RandomBotsPerInterval, maxAllowedBotCount);

        // Single RNG instance for all shuffling
        std::mt19937 rng(std::chrono::steady_clock::now().time_since_epoch().count());

        // Only need to track the Alliance count, as it's in Phase 1
        uint32 totalRatio = sPlayerbotAIConfig.RandomBotAllianceRatio + sPlayerbotAIConfig.RandomBotHordeRatio;
        uint32 allowedAllianceCount = maxAllowedBotCount * (sPlayerbotAIConfig.RandomBotAllianceRatio) / totalRatio;

        uint32 remainder = maxAllowedBotCount * (sPlayerbotAIConfig.RandomBotAllianceRatio) % totalRatio;

        // Fix #1082: Randomly add one based on reminder
        if (remainder && urand(1, totalRatio) <= remainder)
            allowedAllianceCount++;

        // Playerbots.Population.Rotation: the whole roster, in the schedule's order, each bot online until the
        // rotation swaps it out
        bool const rotation = Population::IsRotation();

        // Pre-map all characters from every RNDbot account: Population's roster in memory, in guid order
        struct CharacterInfo
        {
            uint32 guid;
            uint8 rClass;
            uint8 rRace;
        };
        std::vector<CharacterInfo> allCharacters;

        std::vector<PopulationRoster::Entry> const& roster = Population::Roster(rndBotTypeAccounts);
        auto const enumerationStart = std::chrono::steady_clock::now();
        allCharacters.reserve(roster.size());
        for (PopulationRoster::Entry const& entry : roster)
            allCharacters.push_back({entry.guid, entry.classId, entry.race});

        auto const enumerationElapsed = std::chrono::steady_clock::now() - enumerationStart;
        uint64 const enumerationMicros =
            std::chrono::duration_cast<std::chrono::microseconds>(enumerationElapsed).count();
        Population::NoteEnumeration(enumerationMicros, allCharacters.size());

        // Shuffle for class balance
        if (rotation)
            std::sort(allCharacters.begin(), allCharacters.end(), [](CharacterInfo const& a, CharacterInfo const& b)
                      { return Population::LoginBefore(a.guid, b.guid); });
        else
            std::shuffle(allCharacters.begin(), allCharacters.end(), rng);

        // Separate characters by faction for phased login
        std::vector<CharacterInfo> allianceChars;
        std::vector<CharacterInfo> hordeChars;

        for (auto const& charInfo : allCharacters)
        {
            if (IsAlliance(charInfo.rRace))
                allianceChars.push_back(charInfo);

            else
                hordeChars.push_back(charInfo);
        }

        // Lambda to handle bot login logic
        auto tryLoginBot = [&](CharacterInfo const& charInfo) -> bool
        {
            if (LadderMgr::Instance().IsAway(charInfo.guid))
                return false;

            if (rotation && !Population::InRoster(charInfo.guid))
                return false;

            if (GetEventValue(charInfo.guid, "add") ||
                GetPlayerBot(charInfo.guid) ||
                currentBots.contains(charInfo.guid) ||
                (sPlayerbotAIConfig.DisableDeathKnightLogin && charInfo.rClass == CLASS_DEATH_KNIGHT))
                return false;

            // Deleted outside Population (a GM's character delete): it leaves the roster
            if (!sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(charInfo.guid)))
            {
                Population::RemoveFromRoster(charInfo.guid);
                return false;
            }

            SetEventValue(charInfo.guid, "add", 1, YEAR);
            currentBots.insert(charInfo.guid);
            if (rotation)
                Population::NoteLogin(charInfo.guid);

            return true;
        };

        // PHASE 1: Log-in Alliance bots up to allowedAllianceCount
        for (auto const& charInfo : allianceChars)
        {
            if (!allowedAllianceCount)
                break;

            if (tryLoginBot(charInfo))
            {
                maxAllowedBotCount--;
                allowedAllianceCount--;
            }
        }

        // PHASE 2: Log-in Horde bots up to maxAllowedBotCount
        for (auto const& charInfo : hordeChars)
        {
            if (!maxAllowedBotCount)
                break;

            if (tryLoginBot(charInfo))
                maxAllowedBotCount--;
        }

        // PHASE 3: If maxAllowedBotCount wasn't reached, log-in more Alliance bots
        for (auto const& charInfo : allianceChars)
        {
            if (!maxAllowedBotCount)
                break;

            if (tryLoginBot(charInfo))
                maxAllowedBotCount--;
        }

        // PHASE 4: An error is given if maxAllowedBotCount is still not reached
        if (maxAllowedBotCount)
        {
            if (missingBotsTimer == 0)
                missingBotsTimer = GetEpochTime().count();

            if (GetEpochTime().count() - missingBotsTimer >= 10)
            {
                // GP13: silent while the level-1 stream still fills the roster up to the online count
                bool const streamFilling = Population::StreamOn() && roster.size() < GetEventValue(0, "bot_count");
                if (!streamFilling)
                {
                    int divisor = RandomPlayerbotFactory::CalculateAvailableCharsPerAccount();
                    uint32 moreAccountsNeeded = (maxAllowedBotCount + divisor - 1) / divisor;
                    LOG_ERROR("playerbots",
                              "Can't log-in all the requested bots. Try increasing RandomBotAccountCount in your conf "
                              "file.\n{} more accounts needed.",
                              moreAccountsNeeded);
                }
                missingBotsTimer = 0;   // Reset timer so error is not spammed every tick
            }
        }
        else
            missingBotsTimer = 0;       // Reset timer if logins for this interval were successful
    }
    else
    {
        missingBotsTimer = 0;           // Reset timer if there's enough bots
        Population::FlushEnumeration();
    }

    return currentBots.size();
}

// Whether a randombot can be safely logged out right now for a population downsize. Ineligible Bots are skipped
// and simply get trimmed on a later tick, if they become free and there's still unfulfilled demand for logouts.
bool RandomPlayerbotMgr::IsRemovableBot(Player* bot)
{
    return bot && IsRandomBot(bot) && PopulationPolicy::MayLogOut(Population::LogoutFactsOf(bot));
}

void RandomPlayerbotMgr::LogoutRandomBot(ObjectGuid guid, char const* source)
{
    // The facts read again as an audit: the decision is made, the row only records whether the rule agreed
    if (EventLog::Wanted())
    {
        if (Player* bot = GetPlayerBot(guid))
        {
            uint32 const keeps = PopulationPolicy::LogoutKeeps(Population::LogoutFactsOf(bot));
            EventLog::Emit(bot, EventLog::EventType::Logout, source, keeps, keeps ? 1 : 0);
        }
    }

    LogoutPlayerBot(guid);
}

// Logs out randombots when the online population is above the target count for this cycle.
uint32 RandomPlayerbotMgr::RemoveRandomBots()
{
    uint32 maxAllowedBotCount = GetEventValue(0, "bot_count");

    if (currentBots.size() <= maxAllowedBotCount)
        return 0;

    // Per-tick cap keeps the downsize gradual, matching how AddRandomBots throttles logins.
    uint32 toRemove = std::min(sPlayerbotAIConfig.RandomBotsPerInterval,
                               (uint32)(currentBots.size() - maxAllowedBotCount));

    // Ineligible bots still count toward their faction, as they keep occupying its share.
    std::vector<ObjectGuid> allianceBots;
    std::vector<ObjectGuid> hordeBots;
    uint32 onlineAlliance = 0;
    uint32 onlineHorde = 0;
    for (auto const& [guid, bot] : playerBots)
    {
        if (!IsRandomBot(bot))
            continue;

        bool isAlliance = IsAlliance(bot->getRace());
        if (isAlliance)
            onlineAlliance++;
        else
            onlineHorde++;

        if (!IsRemovableBot(bot))
            continue;

        if (isAlliance)
            allianceBots.push_back(guid);
        else
            hordeBots.push_back(guid);
    }

    // Each faction is trimmed to its share of the target, so one at or below its share is left alone.
    uint32 totalRatio = sPlayerbotAIConfig.RandomBotAllianceRatio + sPlayerbotAIConfig.RandomBotHordeRatio;
    uint32 keepAlliance = maxAllowedBotCount * sPlayerbotAIConfig.RandomBotAllianceRatio / totalRatio;
    uint32 remainder = maxAllowedBotCount * sPlayerbotAIConfig.RandomBotAllianceRatio % totalRatio;
    if (remainder && urand(1, totalRatio) <= remainder)
        keepAlliance++;
    uint32 keepHorde = maxAllowedBotCount - keepAlliance;

    uint32 removeAlliance = onlineAlliance > keepAlliance ? onlineAlliance - keepAlliance : 0;
    uint32 removeHorde = onlineHorde > keepHorde ? onlineHorde - keepHorde : 0;

    // Never remove more than are actually available in each faction this tick.
    removeAlliance = std::min(removeAlliance, (uint32)allianceBots.size());
    removeHorde = std::min(removeHorde, (uint32)hordeBots.size());

    // Proportional split, so a budget-limited tick does not drain one faction first.
    if (removeAlliance + removeHorde > toRemove)
    {
        uint32 budgetAlliance = toRemove * removeAlliance / (removeAlliance + removeHorde);
        removeAlliance = std::min(removeAlliance, budgetAlliance);
        removeHorde = std::min(removeHorde, toRemove - budgetAlliance);
    }

    // playerBots is ordered by GUID, so without a shuffle the lowest GUIDs would always be the ones logged out.
    std::shuffle(allianceBots.begin(), allianceBots.end(), RandomEngine::Instance());
    std::shuffle(hordeBots.begin(), hordeBots.end(), RandomEngine::Instance());

    std::vector<ObjectGuid> toLogout;
    toLogout.insert(toLogout.end(), allianceBots.begin(), allianceBots.begin() + removeAlliance);
    toLogout.insert(toLogout.end(), hordeBots.begin(), hordeBots.begin() + removeHorde);

    // Reuse the same teardown as the 'add' event expiry path from ProcessBot.
    for (ObjectGuid guid : toLogout)
    {
        uint32 bot = guid.GetCounter();
        SetEventValue(bot, "add", 0, 0);
        currentBots.erase(bot);
        LogoutRandomBot(guid, "trim");
    }

    if (!toLogout.empty())
        LOG_DEBUG("playerbots", "Logged-out {} randombots to match target count of {}", toLogout.size(),
                  maxAllowedBotCount);

    return toLogout.size();
}

// Population target for RandomBotCountMode 2: a 24 hour cycle ramping from MinRandomBots at RandomBotCountMinTime
// up to MaxRandomBots at RandomBotCountMaxTime, then back down. The target population count is calculated from the
// clock at each interval, so the count is never desynced by a server shutdown/restart.
uint32 RandomPlayerbotMgr::GetScheduledBotCount()
{
    uint32 minCount = sPlayerbotAIConfig.MinRandomBots;
    uint32 maxCount = sPlayerbotAIConfig.MaxRandomBots;

    // No variation if either of the min/max values are equal to each other.
    if (sPlayerbotAIConfig.RandomBotCountMinTime == sPlayerbotAIConfig.RandomBotCountMaxTime || minCount == maxCount)
        return maxCount;

    // Timings are tracked by the second for accurate ramping.
    std::tm localTime = Acore::Time::TimeBreakdown(GameTime::GetGameTime().count());
    uint32 localTimeOfDay = localTime.tm_hour * HOUR + localTime.tm_min * MINUTE + localTime.tm_sec;
    uint32 minCountTime = sPlayerbotAIConfig.RandomBotCountMinTime * HOUR;
    uint32 maxCountTime = sPlayerbotAIConfig.RandomBotCountMaxTime * HOUR;

    // Offsets run forward from minCountTime and wrap, so a maxCountTime earlier in the day needs no separate case.
    uint32 sinceMinCount = (localTimeOfDay + DAY - minCountTime) % DAY;
    uint32 riseDuration = (maxCountTime + DAY - minCountTime) % DAY;
    uint32 fallDuration = DAY - riseDuration;

    uint64 range = maxCount - minCount; // uint64, for a cursed server with more than 49710 bots.

    if (sinceMinCount < riseDuration)
        return static_cast<uint32>(minCount + range * sinceMinCount / riseDuration);

    return static_cast<uint32>(maxCount - range * (sinceMinCount - riseDuration) / fallDuration);
}

void RandomPlayerbotMgr::LoadBattleMastersCache()
{
    BattleMastersCache.clear();
    BattleMasterSpawnIds.clear();

    LOG_INFO("playerbots", "Loading Battlemasters Cache...");

    QueryResult result = WorldDatabase.Query("SELECT `entry`,`bg_template` FROM `battlemaster_entry`");

    if (!result)
    {
        return;
    }

    std::vector<std::pair<uint32, uint32>> battleMasterEntries;
    do
    {
        Field* fields = result->Fetch();
        uint32 entry = fields[0].Get<uint32>();
        battleMasterEntries.emplace_back(entry, fields[1].Get<uint32>());
        BattleMasterSpawnIds.emplace(entry, 0);
    } while (result->NextRow());

    // Resolve every entry to its first spawn once; 0 marks entries with no static spawn.
    for (auto const& [spawnId, creatureData] : sObjectMgr->GetAllCreatureData())
    {
        auto spawnIt = BattleMasterSpawnIds.find(creatureData.id);
        if (spawnIt != BattleMasterSpawnIds.end() && !spawnIt->second)
            spawnIt->second = spawnId;
    }

    uint32 count = 0;

    for (auto const& [entry, bgTypeId] : battleMasterEntries)
    {
        ++count;

        CreatureTemplate const* bmaster = sObjectMgr->GetCreatureTemplate(entry);
        if (!bmaster)
            continue;

        FactionTemplateEntry const* bmFaction = sFactionTemplateStore.LookupEntry(bmaster->faction);
        uint32 bmFactionId = bmFaction->faction;
        FactionEntry const* bmParentFaction = sFactionStore.LookupEntry(bmFactionId);
        uint32 bmParentTeam = bmParentFaction->team;
        TeamId bmTeam = TEAM_NEUTRAL;
        if (bmParentTeam == 891)
            bmTeam = TEAM_ALLIANCE;

        if (bmFactionId == 189)
            bmTeam = TEAM_ALLIANCE;

        if (bmParentTeam == 892)
            bmTeam = TEAM_HORDE;

        if (bmFactionId == 66)
            bmTeam = TEAM_HORDE;

        BattleMastersCache[bmTeam][BattlegroundTypeId(bgTypeId)].insert(
            BattleMastersCache[bmTeam][BattlegroundTypeId(bgTypeId)].end(), entry);
        LOG_DEBUG("playerbots", "Cached Battlemaster #{} for BG Type {} ({})", entry, bgTypeId,
                  bmTeam == TEAM_ALLIANCE ? "Alliance"
                  : bmTeam == TEAM_HORDE  ? "Horde"
                                          : "Neutral");
    }

    LOG_INFO("playerbots", ">> Loaded {} battlemaster entries", count);
}

std::vector<uint32> parseBrackets(std::string const& str)
{
    std::vector<uint32> brackets;
    std::stringstream ss(str);
    std::string item;

    while (std::getline(ss, item, ','))
    {
        brackets.push_back(static_cast<uint32>(std::stoi(item)));
    }

    return brackets;
}

namespace
{
void LeaveBgQueue(Player& bot, BattlegroundTypeId bgTypeId)
{
    constexpr uint8 noArena = 0;
    constexpr uint8 unknown = 0;
    constexpr uint16 always = 0x1F90;
    constexpr uint8 leaves = 0;
    WorldPacket* const packet = new WorldPacket(CMSG_BATTLEFIELD_PORT, 20);
    *packet << noArena << unknown << uint32(bgTypeId) << always << leaves;
    bot.GetSession()->QueuePacket(packet);
}
}  // namespace

void RandomPlayerbotMgr::CheckBgQueue()
{
    if (!BgCheckTimer)
    {
        BgCheckTimer = GetEpochTime().count();
        return;  // Exit immediately after initializing the timer
    }

    if (GetEpochTime().count() < BgCheckTimer)
    {
        return;  // No need to proceed if the current time is less than the timer
    }

    // Update the timer to the current time
    BgCheckTimer = GetEpochTime().count();

    LOG_DEBUG("playerbots", "Checking BG Queue...");

    // Initialize Battleground Data (do not clear here)

    for (int bracket = BG_BRACKET_ID_FIRST; bracket < MAX_BATTLEGROUND_BRACKETS; ++bracket)
    {
        for (int queueType = BATTLEGROUND_QUEUE_AV; queueType < MAX_BATTLEGROUND_QUEUE_TYPES; ++queueType)
        {
            BattlegroundData[queueType][bracket] = BattlegroundInfo();
        }
    }

    // A participant may level past the queue's bracket while waiting or inside the match.
    // Use the bracket assigned by the queue or the instance, never their current level.
    auto getQueueBracket = [&](Player* participant, Battleground* bg, uint8 slot,
                               BattlegroundQueueTypeId queueTypeId, uint32 mapId) -> PvPDifficultyEntry const*
    {
        if (participant->InBattleground() && participant->GetCurrentBattlegroundQueueSlot() == slot)
            return bg ? GetBattlegroundBracketById(mapId, bg->GetBracketId()) : nullptr;

        GroupQueueInfo groupInfo;
        BattlegroundQueue& queue = sBattlegroundMgr->GetBattlegroundQueue(queueTypeId);
        if (!queue.GetPlayerGroupInfoData(participant->GetGUID(), &groupInfo))
            return nullptr;
        return GetBattlegroundBracketById(mapId, BattlegroundBracketId(groupInfo.BracketId));
    };

    // Process real players and populate Battleground Data with player/queue count
    // Opens a queue for bots to join
    for (Player* player : players)
    {
        // Skip player if not currently in a queue
        if (!player->InBattlegroundQueue())
            continue;

        Battleground* bg = player->GetBattleground(true);
        if (bg && bg->GetStatus() == STATUS_WAIT_LEAVE)
            continue;

        TeamId teamId = player->GetTeamId();

        for (uint8 queueType = 0; queueType < PLAYER_MAX_BATTLEGROUND_QUEUES; ++queueType)
        {
            BattlegroundQueueTypeId queueTypeId = player->GetBattlegroundQueueTypeId(queueType);
            if (queueTypeId == BATTLEGROUND_QUEUE_NONE)
                continue;

            // Check if real player is able to create/join this queue
            BattlegroundTypeId bgTypeId = sBattlegroundMgr->BGTemplateId(queueTypeId);
            uint32 mapId = sBattlegroundMgr->GetBattlegroundTemplate(bgTypeId)->GetMapId();
            PvPDifficultyEntry const* pvpDiff = getQueueBracket(player, bg, queueType, queueTypeId, mapId);
            if (!pvpDiff)
                continue;

            // If player is allowed, populate the BattlegroundData with the appropriate level requirements
            BattlegroundBracketId bracketId = pvpDiff->GetBracketId();
            BattlegroundData[queueTypeId][bracketId].minLevel = pvpDiff->minLevel;
            BattlegroundData[queueTypeId][bracketId].maxLevel = pvpDiff->maxLevel;

            // Arena logic
            bool isRated = false;
            if (BattlegroundMgr::BGArenaType(queueTypeId))
            {
                BattlegroundQueue& bgQueue = sBattlegroundMgr->GetBattlegroundQueue(queueTypeId);
                GroupQueueInfo ginfo;

                if (bgQueue.GetPlayerGroupInfoData(player->GetGUID(), &ginfo))
                {
                    isRated = ginfo.IsRated;
                }

                if (bgQueue.IsPlayerInvitedToRatedArena(player->GetGUID()) ||
                    (player->InArena() && bg->isRated()))
                    isRated = true;

                if (isRated)
                    BattlegroundData[queueTypeId][bracketId].ratedArenaPlayerCount++;
                else
                    BattlegroundData[queueTypeId][bracketId].skirmishArenaPlayerCount++;
            }
            // BG Logic
            else
            {
                if (teamId == TEAM_ALLIANCE)
                    BattlegroundData[queueTypeId][bracketId].bgAlliancePlayerCount++;
                else
                    BattlegroundData[queueTypeId][bracketId].bgHordePlayerCount++;

                // If a player has joined the BG, update the instance count in BattlegroundData (for consistency)
                if (player->InBattleground() && player->GetCurrentBattlegroundQueueSlot() == queueType)
                {
                    std::vector<uint32>* instanceIds = nullptr;
                    uint32 instanceId = bg->GetInstanceID();

                    instanceIds = &BattlegroundData[queueTypeId][bracketId].bgInstances;
                    if (instanceIds &&
                        std::find(instanceIds->begin(), instanceIds->end(), instanceId) == instanceIds->end())
                        instanceIds->push_back(instanceId);

                    BattlegroundData[queueTypeId][bracketId].bgInstanceCount = instanceIds->size();

                    std::vector<uint32>& playerInstances = BattlegroundData[queueTypeId][bracketId].bgPlayerInstances;
                    if (std::find(playerInstances.begin(), playerInstances.end(), instanceId) == playerInstances.end())
                        playerInstances.push_back(instanceId);
                    BattlegroundData[queueTypeId][bracketId].bgInstanceCapacity[instanceId] =
                        bg->GetMaxPlayersPerTeam();
                }
            }

            if (!player->IsInvitedForBattlegroundInstance() && !player->InBattleground())
            {
                if (BattlegroundMgr::BGArenaType(queueTypeId))
                {
                    if (isRated)
                        BattlegroundData[queueTypeId][bracketId].activeRatedArenaQueue = 1;
                    else
                        BattlegroundData[queueTypeId][bracketId].activeSkirmishArenaQueue = 1;
                }
                else
                {
                    BattlegroundData[queueTypeId][bracketId].activeBgQueue = 1;
                }
            }
        }
    }

    // Process player bots
    for (auto& [guid, bot] : playerBots)
    {
        if (!bot || !bot->InBattlegroundQueue() || !bot->IsInWorld() || !IsRandomBot(bot))
            continue;

        Battleground* bg = bot->GetBattleground(true);
        if (bg && bg->GetStatus() == STATUS_WAIT_LEAVE)
            continue;

        TeamId teamId = bot->GetTeamId();

        for (uint8 queueType = 0; queueType < PLAYER_MAX_BATTLEGROUND_QUEUES; ++queueType)
        {
            BattlegroundQueueTypeId queueTypeId = bot->GetBattlegroundQueueTypeId(queueType);
            if (queueTypeId == BATTLEGROUND_QUEUE_NONE)
                continue;

            BattlegroundTypeId bgTypeId = sBattlegroundMgr->BGTemplateId(queueTypeId);
            uint32 mapId = sBattlegroundMgr->GetBattlegroundTemplate(bgTypeId)->GetMapId();
            PvPDifficultyEntry const* pvpDiff = getQueueBracket(bot, bg, queueType, queueTypeId, mapId);
            if (!pvpDiff)
                continue;

            BattlegroundBracketId bracketId = pvpDiff->GetBracketId();
            // Who has outgrown the bracket would play those far below
            PvPDifficultyEntry const* const own = GetBattlegroundBracketByLevel(mapId, bot->GetLevel());
            if (!BattlegroundMgr::BGArenaType(queueTypeId) && !bot->InBattleground() && !bot->GetGroup() &&
                !bot->IsInvitedForBattlegroundInstance() && own && own->GetBracketId() != bracketId)
            {
                LeaveBgQueue(*bot, bgTypeId);
                continue;
            }

            BattlegroundData[queueTypeId][bracketId].minLevel = pvpDiff->minLevel;
            BattlegroundData[queueTypeId][bracketId].maxLevel = pvpDiff->maxLevel;

            if (BattlegroundMgr::BGArenaType(queueTypeId))
            {
                bool isRated = false;
                BattlegroundQueue& bgQueue = sBattlegroundMgr->GetBattlegroundQueue(queueTypeId);
                GroupQueueInfo ginfo;

                if (bgQueue.GetPlayerGroupInfoData(guid, &ginfo))
                {
                    isRated = ginfo.IsRated;
                }

                if (bgQueue.IsPlayerInvitedToRatedArena(guid) || (bot->InArena() && bg->isRated()))
                    isRated = true;

                if (isRated)
                    BattlegroundData[queueTypeId][bracketId].ratedArenaBotCount++;
                else
                    BattlegroundData[queueTypeId][bracketId].skirmishArenaBotCount++;
            }
            else
            {
                if (teamId == TEAM_ALLIANCE)
                    BattlegroundData[queueTypeId][bracketId].bgAllianceBotCount++;
                else
                    BattlegroundData[queueTypeId][bracketId].bgHordeBotCount++;

                if (PlayerbotAI::IsHeal(bot))
                    ++BattlegroundData[queueTypeId][bracketId].BgHealers[teamId];
            }

            if (bot->InBattleground() && bot->GetCurrentBattlegroundQueueSlot() == queueType)
            {
                std::vector<uint32>* instanceIds = nullptr;
                uint32 instanceId = bg->GetInstanceID();
                bool isArena = false;
                bool isRated = false;

                // Arena logic
                if (bot->InArena())
                {
                    isArena = true;
                    if (bg->isRated())
                    {
                        isRated = true;
                        instanceIds = &BattlegroundData[queueTypeId][bracketId].ratedArenaInstances;
                    }
                    else
                    {
                        instanceIds = &BattlegroundData[queueTypeId][bracketId].skirmishArenaInstances;
                    }
                }
                // BG Logic
                else
                {
                    instanceIds = &BattlegroundData[queueTypeId][bracketId].bgInstances;
                    BattlegroundData[queueTypeId][bracketId].bgInstanceCapacity[instanceId] =
                        bg->GetMaxPlayersPerTeam();
                    ++BattlegroundData[queueTypeId][bracketId].bgInstanceBots[instanceId][teamId];
                }

                if (instanceIds &&
                    std::find(instanceIds->begin(), instanceIds->end(), instanceId) == instanceIds->end())
                    instanceIds->push_back(instanceId);

                if (isArena)
                {
                    if (isRated)
                        BattlegroundData[queueTypeId][bracketId].ratedArenaInstanceCount = instanceIds->size();
                    else
                        BattlegroundData[queueTypeId][bracketId].skirmishArenaInstanceCount = instanceIds->size();
                }
                else
                {
                    BattlegroundData[queueTypeId][bracketId].bgInstanceCount = instanceIds->size();
                }
            }
        }
    }

    // If enabled, wait for all bots to have logged in before queueing for Arena's / BG's
    if (sPlayerbotAIConfig.RandomBotAutoJoinBG && playerBots.size() >= GetMaxAllowedBotCount())
    {
        int32 const ratedArenaBracket = RatedArenaBracket(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
        uint32 randomBotAutoJoinBGRatedArena2v2Count = sPlayerbotAIConfig.RandomBotAutoJoinBGRatedArena2v2Count;
        uint32 randomBotAutoJoinBGRatedArena3v3Count = sPlayerbotAIConfig.RandomBotAutoJoinBGRatedArena3v3Count;
        uint32 randomBotAutoJoinBGRatedArena5v5Count = sPlayerbotAIConfig.RandomBotAutoJoinBGRatedArena5v5Count;

        uint32 randomBotAutoJoinBGICCount = sPlayerbotAIConfig.RandomBotAutoJoinBGICCount;
        uint32 const saCount = sPlayerbotAIConfig.RandomBotAutoJoinBGSACount;
        uint32 randomBotAutoJoinBGEYCount = sPlayerbotAIConfig.RandomBotAutoJoinBGEYCount;
        uint32 randomBotAutoJoinBGAVCount = sPlayerbotAIConfig.RandomBotAutoJoinBGAVCount;
        uint32 randomBotAutoJoinBGABCount = sPlayerbotAIConfig.RandomBotAutoJoinBGABCount;
        uint32 randomBotAutoJoinBGWSCount = sPlayerbotAIConfig.RandomBotAutoJoinBGWSCount;

        std::vector<uint32> icBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinICBrackets);
        std::vector<uint32> const saBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinSABrackets);
        std::vector<uint32> eyBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinEYBrackets);
        std::vector<uint32> avBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinAVBrackets);
        std::vector<uint32> abBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinABBrackets);
        std::vector<uint32> wsBrackets = parseBrackets(sPlayerbotAIConfig.RandomBotAutoJoinWSBrackets);

        // Check both bgInstanceCount / bgInstances.size
        // to help counter against potentional inconsistencies.
        // Playerbots.RandomBotAutoJoinRatedArenaQueueSlots: up to that many matches' worth of captains may queue until
        // the next check (1: one match at a time), never more than the count still allows.
        // Playerbots.RandomBotAutoJoinRatedArenaUncapped: every free team queues (RatedArenaCaptainMayQueue)
        uint32 const ratedQueueSlots = sPlayerbotAIConfig.Lone.RatedQueueSlots;
        bool const ratedQueueUncapped = sPlayerbotAIConfig.Lone.RatedQueueUncapped;
        auto updateRatedArenaInstanceCount = [&](uint32 queueType, uint32 bracket, uint32 minCount)
        {
            BattlegroundInfo& info = BattlegroundData[queueType][bracket];
            uint32 const running =
                std::max(info.ratedArenaInstanceCount, static_cast<uint32>(info.ratedArenaInstances.size()));
            uint32 const open = RatedArenaQueueOpening(ratedQueueSlots, minCount, running, ratedQueueUncapped);
            info.activeRatedArenaQueue = std::max(info.activeRatedArenaQueue, open);
        };

        auto updateBGInstanceCount = [&](uint32 queueType, std::vector<uint32> brackets, uint32 minCount)
        {
            for (uint32 bracket : brackets)
            {
                BattlegroundData[queueType][bracket].bgAutoJoinTarget = minCount;
                if (BattlegroundData[queueType][bracket].activeBgQueue == 0 &&
                    BattlegroundData[queueType][bracket].bgInstanceCount < minCount &&
                    BattlegroundData[queueType][bracket].bgInstances.size() < minCount)
                    BattlegroundData[queueType][bracket].activeBgQueue = 1;
            }
        };

        // Update rated arena instance counts
        if (ratedArenaBracket >= 0)
        {
            uint32 const bracket = static_cast<uint32>(ratedArenaBracket);
            updateRatedArenaInstanceCount(BATTLEGROUND_QUEUE_2v2, bracket, randomBotAutoJoinBGRatedArena2v2Count);
            updateRatedArenaInstanceCount(BATTLEGROUND_QUEUE_3v3, bracket, randomBotAutoJoinBGRatedArena3v3Count);
            updateRatedArenaInstanceCount(BATTLEGROUND_QUEUE_5v5, bracket, randomBotAutoJoinBGRatedArena5v5Count);
        }

        // Update battleground instance counts
        updateBGInstanceCount(BATTLEGROUND_QUEUE_IC, icBrackets, randomBotAutoJoinBGICCount);
        updateBGInstanceCount(BATTLEGROUND_QUEUE_SA, saBrackets, saCount);
        updateBGInstanceCount(BATTLEGROUND_QUEUE_EY, eyBrackets, randomBotAutoJoinBGEYCount);
        updateBGInstanceCount(BATTLEGROUND_QUEUE_AV, avBrackets, randomBotAutoJoinBGAVCount);
        updateBGInstanceCount(BATTLEGROUND_QUEUE_AB, abBrackets, randomBotAutoJoinBGABCount);
        updateBGInstanceCount(BATTLEGROUND_QUEUE_WS, wsBrackets, randomBotAutoJoinBGWSCount);
    }

    NoteOpenSides();
    LogBattlegroundInfo();
}

void RandomPlayerbotMgr::NoteOpenSides()
{
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    for (auto& [queueType, brackets] : BattlegroundData)
    {
        BattlegroundQueueTypeId const queueTypeId = BattlegroundQueueTypeId(queueType);
        Battleground const* const bg =
            sBattlegroundMgr->GetBattlegroundTemplate(BattlegroundMgr::BGTemplateId(queueTypeId));
        if (!bg || BattlegroundMgr::BGArenaType(queueTypeId))
            continue;

        for (auto& [bracket, info] : brackets)
        {
            std::array<uint32, PVP_TEAMS_COUNT>& since = _bgOpenSinceMs[{queueType, bracket}];
            for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
            {
                if (info.BgMembers(team) >= info.DemandedBgSlotsPerTeam(bg->GetMaxPlayersPerTeam(), team))
                    since[team] = 0;
                else if (!since[team])
                    since[team] = now;
            }

            info.BgOpenSinceMs = since;
        }
    }
}

void RandomPlayerbotMgr::LogBattlegroundInfo()
{
    for (auto const& queueTypePair : BattlegroundData)
    {
        uint8 queueType = queueTypePair.first;

        BattlegroundQueueTypeId queueTypeId = BattlegroundQueueTypeId(queueType);

        if (uint8 type = BattlegroundMgr::BGArenaType(queueTypeId))
        {
            for (auto const& bracketIdPair : queueTypePair.second)
            {
                auto& bgInfo = bracketIdPair.second;
                if (bgInfo.minLevel == 0)
                    continue;
                LOG_INFO("playerbots",
                         "ARENA:{} {}: Player (Skirmish:{}, Rated:{}) Bots (Skirmish:{}, Rated:{}) Total (Skirmish:{} "
                         "Rated:{}), Instances (Skirmish:{} Rated:{})",
                         type == ARENA_TYPE_2v2   ? "2v2"
                         : type == ARENA_TYPE_3v3 ? "3v3"
                                                  : "5v5",
                         std::to_string(bgInfo.minLevel) + "-" + std::to_string(bgInfo.maxLevel),
                         bgInfo.skirmishArenaPlayerCount, bgInfo.ratedArenaPlayerCount, bgInfo.skirmishArenaBotCount,
                         bgInfo.ratedArenaBotCount, bgInfo.skirmishArenaPlayerCount + bgInfo.skirmishArenaBotCount,
                         bgInfo.ratedArenaPlayerCount + bgInfo.ratedArenaBotCount, bgInfo.skirmishArenaInstanceCount,
                         bgInfo.ratedArenaInstanceCount);
            }
            continue;
        }

        BattlegroundTypeId bgTypeId = BattlegroundMgr::BGTemplateId(queueTypeId);
        std::string _bgType;
        switch (bgTypeId)
        {
            case BATTLEGROUND_AV:
                _bgType = "AV";
                break;
            case BATTLEGROUND_WS:
                _bgType = "WSG";
                break;
            case BATTLEGROUND_AB:
                _bgType = "AB";
                break;
            case BATTLEGROUND_EY:
                _bgType = "EotS";
                break;
            case BATTLEGROUND_RB:
                _bgType = "Random";
                break;
            case BATTLEGROUND_SA:
                _bgType = "SotA";
                break;
            case BATTLEGROUND_IC:
                _bgType = "IoC";
                break;
            default:
                _bgType = "Other";
                break;
        }

        for (auto const& bracketIdPair : queueTypePair.second)
        {
            auto& bgInfo = bracketIdPair.second;
            if (bgInfo.minLevel == 0)
                continue;

            LOG_INFO("playerbots",
                     "BG:{} {}: Player ({}:{}) Bot ({}:{}) Total (A:{} H:{}), Instances {}, Active Queue: {}", _bgType,
                     std::to_string(bgInfo.minLevel) + "-" + std::to_string(bgInfo.maxLevel),
                     bgInfo.bgAlliancePlayerCount, bgInfo.bgHordePlayerCount, bgInfo.bgAllianceBotCount,
                     bgInfo.bgHordeBotCount, bgInfo.bgAlliancePlayerCount + bgInfo.bgAllianceBotCount,
                     bgInfo.bgHordePlayerCount + bgInfo.bgHordeBotCount, bgInfo.bgInstanceCount, bgInfo.activeBgQueue);
        }
    }
    LOG_DEBUG("playerbots", "BG Queue check finished");
}

void RandomPlayerbotMgr::CheckLfgQueue()
{
    PLAYERBOT_CHECK_WORLD_THREAD("RandomPlayerbotMgr LFG queue check");  // Reads LFGMgr, which inserts on read

    if (!LfgCheckTimer || GetEpochTime().count() > (LfgCheckTimer + 30))
        LfgCheckTimer = GetEpochTime().count();

    LOG_DEBUG("playerbots", "Checking LFG Queue...");

    // Clear LFG list
    LfgDungeons[TEAM_ALLIANCE].clear();
    LfgDungeons[TEAM_HORDE].clear();

    for (std::vector<Player*>::iterator i = players.begin(); i != players.end(); ++i)
    {
        Player* player = *i;
        if (!player || !player->IsInWorld())
            continue;

        Group* group = player->GetGroup();
        ObjectGuid guid = group ? group->GetGUID() : player->GetGUID();

        lfg::LfgState gState = sLFGMgr->GetState(guid);
        if (gState != lfg::LFG_STATE_NONE && gState < lfg::LFG_STATE_DUNGEON)
        {
            lfg::LfgDungeonSet const& dList = sLFGMgr->GetSelectedDungeons(player->GetGUID());
            for (lfg::LfgDungeonSet::const_iterator itr = dList.begin(); itr != dList.end(); ++itr)
            {
                lfg::LFGDungeonData const* dungeon = sLFGMgr->GetLFGDungeon(*itr);
                if (!dungeon)
                    continue;

                LfgDungeons[player->GetTeamId()].push_back(dungeon->id);
            }
        }
    }

    LOG_DEBUG("playerbots", "LFG Queue check finished");
}

void RandomPlayerbotMgr::CheckPlayers()
{
    if (!PlayersCheckTimer || GetEpochTime().count() > (PlayersCheckTimer + 60))
        PlayersCheckTimer = GetEpochTime().count();

    LOG_INFO("playerbots", "Checking Players...");

    if (!playersLevel)
        playersLevel = sPlayerbotAIConfig.RandomBotStartingLevel;

    for (std::vector<Player*>::iterator i = players.begin(); i != players.end(); ++i)
    {
        Player* player = *i;

        if (player->IsGameMaster())
            continue;

        // if (player->GetSession()->GetSecurity() > SEC_PLAYER)
        //     continue;

        if (player->GetLevel() > playersLevel)
            playersLevel = player->GetLevel() + 3;
    }

    LOG_INFO("playerbots", "Max player level is {}, max bot level set to {}", playersLevel - 3, playersLevel);
}

namespace
{
// The lifecycle kind of a random bot (LifecycleRules.h): on a living world every random bot is persistent
LifecycleRules::Kind RandomBotKind()
{
    return LifecycleRules::KindOf(BotKind::LivingWorld(), sPlayerbotAIConfig.ArenaOnly.Enable,
                                  LadderMgr::Instance().IsHostedOnly());
}
}  // namespace

void RandomPlayerbotMgr::ScheduleRandomize(uint32 bot, uint32 time) { SetEventValue(bot, "randomize", 1, time); }

void RandomPlayerbotMgr::ScheduleTeleport(uint32 bot, uint32 time)
{
    if (!time)
        time = 60 + urand(sPlayerbotAIConfig.RandomBotUpdateInterval, sPlayerbotAIConfig.RandomBotUpdateInterval * 3);

    SetEventValue(bot, "teleport", 1, time);
}

void RandomPlayerbotMgr::ScheduleChangeStrategy(uint32 bot, uint32 time)
{
    if (!time)
        time = urand(sPlayerbotAIConfig.MinRandomBotChangeStrategyTime,
                     sPlayerbotAIConfig.MaxRandomBotChangeStrategyTime);

    SetEventValue(bot, "change_strategy", 1, time);
}

bool RandomPlayerbotMgr::ProcessBot(uint32 bot)
{
    ObjectGuid botGUID = ObjectGuid::Create<HighGuid::Player>(bot);
    Player* player = GetPlayerBot(botGUID);
    PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;

    // A forced open-world fight of the test harness owns its bots until they are back where they came from (no expiry
    // logout either)
    if (player && PvpTestMgr::HoldsForFight(botGUID))
        return false;

    uint32 isValid = LadderMgr::Instance().IsAway(bot) ? 0 : GetEventValue(bot, "add");
    if (!isValid)
    {
        if (!player || PopulationPolicy::MayLogOut(Population::LogoutFactsOf(player)))
        {
            if (player)
                LOG_DEBUG("playerbots", "Bot #{} {}:{} <{}>: log out", bot, IsAlliance(player->getRace()) ? "A" : "H",
                          player->GetLevel(), player->GetName().c_str());
            else
                LOG_DEBUG("playerbots", "Bot #{}: log out", bot);

            SetEventValue(bot, "add", 0, 0);
            currentBots.erase(bot);

            if (player)
                LogoutRandomBot(botGUID, "expiry");
        }

        return false;
    }

    uint32 randomTime;
    if (!player)
    {
        AddPlayerBot(botGUID, 0);
        randomTime = urand(1, 2);

        uint32 randomBotUpdateInterval = _isBotInitializing ? 1 : sPlayerbotAIConfig.RandomBotUpdateInterval;
        randomTime = urand(std::max(5, static_cast<int>(randomBotUpdateInterval * 0.5)),
                           std::max(12, static_cast<int>(randomBotUpdateInterval * 2)));
        SetEventValue(bot, "update", 1, randomTime);

        // do not randomize or teleport immediately after server start (prevent lagging). The events follow the bot's
        // kind (LifecycleRules::AtLogin): an arena ladder server never randomizes, its bots are ladder members whose
        // levels, talents and gear come with them from main; a persistent bot gets no teleport, and its creation is
        // decided in the world, where its played time is known (ProcessPersistentBot)
        LifecycleRules::LoginSchedule const login = LifecycleRules::AtLogin(RandomBotKind(), false);
        if (login.randomize && !GetEventValue(bot, "randomize"))
        {
            randomTime = urand(3, std::max(4, static_cast<int>(randomBotUpdateInterval * 0.4)));
            ScheduleRandomize(bot, randomTime);
        }
        if (login.teleport && !GetEventValue(bot, "teleport"))
        {
            randomTime = urand(std::max(7, static_cast<int>(randomBotUpdateInterval * 0.7)),
                               std::max(14, static_cast<int>(randomBotUpdateInterval * 1.4)));
            ScheduleTeleport(bot, randomTime);
        }

        return true;
    }

    if (!player->IsInWorld())
        return false;

    // Playerbots.ArenaOnly.SpreadContinents: a waiting bot stands on its home continent (at login and after a match;
    // grouped team members too)
    if (sPlayerbotAIConfig.ArenaOnly.Enable && sPlayerbotAIConfig.ArenaOnly.SpreadContinents &&
        PlaceArenaOnlyHome(player))
        return true;

    // Playerbots.ArenaOnly.Enable: a waiting bot that died comes back where it stands; team members are grouped, so
    // the revive in ProcessBot(Player*) below never sees them
    if (sPlayerbotAIConfig.ArenaOnly.Enable && player->isDead() && !SidePlans::InMatch(player) &&
        !player->IsBeingTeleported() && player->GetLevel() >= sPlayerbotAIConfig.RandomBotMinLevel)
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
        return true;
    }

    if (player->GetGroup() || player->HasUnitState(UNIT_STATE_IN_FLIGHT))
        return false;

    uint32 update = GetEventValue(bot, "update");
    if (!update)
    {
        if (botAI)
            botAI->GetAiObjectContext()->GetValue<bool>("random bot update")->Set(true);

        bool update = true;
        if (botAI)
        {
            // botAI->GetAiObjectContext()->GetValue<bool>("random bot update")->Set(true);
            if (!sRandomPlayerbotMgr.IsRandomBot(player))
                update = false;

            Player* const groupLeader = ReachRule::GroupLeaderAnyReach(botAI);
            if (player->GetGroup() && groupLeader)
            {
                PlayerbotAI* groupLeaderBotAI = GET_PLAYERBOT_AI(groupLeader);
                if (!groupLeaderBotAI || IsSelfBot(groupLeader))
                    update = false;
            }

            // if (botAI->HasPlayerNearby(sPlayerbotAIConfig.GrindDistance))
            //     update = false;
        }

        if (update)
            ProcessBot(player);

        randomTime = urand(sPlayerbotAIConfig.MinRandomBotReviveTime, sPlayerbotAIConfig.MaxRandomBotReviveTime);
        SetEventValue(bot, "update", 1, randomTime);

        return true;
    }

    return false;
}

bool RandomPlayerbotMgr::ProcessBot(Player* bot)
{

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return false;

    if (bot->InBattleground())
        return false;

    if (bot->InBattlegroundQueue())
        return false;

    // Also here: the "random bot update" action comes this way, without ProcessBot(uint32)
    if (PvpTestMgr::HoldsForFight(bot->GetGUID()))
        return false;

    uint32 botId = bot->GetGUID().GetCounter();

    // Playerbots.ArenaOnly.Enable: no upkeep outside matches (no randomize, refresh or teleport for the level); a new
    // character below the minimum level still gets its first randomize
    if (sPlayerbotAIConfig.ArenaOnly.Enable && bot->GetLevel() >= sPlayerbotAIConfig.RandomBotMinLevel)
    {
        // A bot that died outside a match comes back where it stands
        if (bot->isDead() && !SidePlans::InMatch(bot))
        {
            bot->ResurrectPlayer(1.0f);
            bot->SpawnCorpseBones();
            return true;
        }

        return false;
    }

    // A persistent bot is not given upstream's lifecycle (LifecycleRules.h): only its creation when due; upstream's
    // body below is not entered
    if (botAI->IsPersistentBot())
        return ProcessPersistentBot(bot);

    // if death revive
    if (bot->isDead())
    {
        if (!GetEventValue(botId, "dead"))
        {
            uint32 randomTime =
                urand(sPlayerbotAIConfig.MinRandomBotReviveTime, sPlayerbotAIConfig.MaxRandomBotReviveTime);
            LOG_DEBUG("playerbots", "Mark bot {} as dead, will be revived in {}s.", bot->GetName().c_str(),
                      randomTime);
            SetEventValue(botId, "dead", 1, DAY);
            SetEventValue(botId, "revive", 1, randomTime);
            return false;
        }

        if (!GetEventValue(botId, "revive"))
        {
            Revive(bot);
            return true;
        }

        return false;
    }

    // leave group if leader is rndbot; a war's raid ends with the war
    Group* group = bot->GetGroup();
    if (group && !group->isLFGGroup() && !group->isBFGroup() && IsRandomBot(group->GetLeader()))
    {
        botAI->LeaveOrDisbandGroup("random_leader");
        LOG_INFO("playerbots", "Bot {} remove from group since leader is random bot.", bot->GetName().c_str());
    }

    // only randomize and teleport idle bots
    if (!IsBusy(bot))
    {
        // randomize
        uint32 randomize = GetEventValue(botId, "randomize");
        if (!randomize && !LadderMgr::Instance().IsHostedOnly())
        {
            // bool randomiser = true;
            // if (player->GetGuildId())
            // {
            //     if (Guild* guild = sGuildMgr->GetGuildById(player->GetGuildId()))
            //     {
            //         if (guild->GetLeaderGUID() == player->GetGUID())
            //         {
            //             for (std::vector<Player*>::iterator i = players.begin(); i != players.end(); ++i)
            //                 GuildTaskMgr::instance().Update(*i, player);
            //         }

            //         uint32 accountId = sCharacterCache->GetCharacterAccountIdByGuid(guild->GetLeaderGUID());
            //         if (!sPlayerbotAIConfig.IsInRandomAccountList(accountId))
            //         {
            //             uint8 rank = player->GetRank();
            //             randomiser = rank < 4 ? false : true;
            //         }
            //     }
            // }
            // if (randomiser)
            // {
            Randomize(bot);
            LOG_DEBUG("playerbots", "Bot #{} {}:{} <{}>: randomized", botId,
                      bot->GetTeamId() == TEAM_ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName());
            uint32 randomTime =
                urand(sPlayerbotAIConfig.MinRandomBotRandomizeTime, sPlayerbotAIConfig.MaxRandomBotRandomizeTime);
            ScheduleRandomize(botId, randomTime);
            return true;
        }

        // uint32 changeStrategy = GetEventValue(bot, "change_strategy");
        // if (!changeStrategy)
        // {
        //     LOG_INFO("playerbots", "Changing strategy for bot  #{} <{}>", bot, player->GetName().c_str());
        //     ChangeStrategy(player);
        //     return true;
        // }

        uint32 teleport = GetEventValue(botId, "teleport");
        if (!teleport)
        {
            LOG_DEBUG("playerbots", "Bot #{} <{}>: teleport for level and refresh", botId, bot->GetName());
            Refresh(bot);
            RandomTeleportForLevel(bot);
            uint32 time = urand(sPlayerbotAIConfig.MinRandomBotTeleportInterval,
                                sPlayerbotAIConfig.MaxRandomBotTeleportInterval);
            ScheduleTeleport(botId, time);
            return true;
        }
    }

    return false;
}

void RandomPlayerbotMgr::Revive(Player* player)
{
    uint32 bot = player->GetGUID().GetCounter();

    // LOG_INFO("playerbots", "Bot {} revived", player->GetName().c_str());
    SetEventValue(bot, "dead", 0, 0);
    SetEventValue(bot, "revive", 0, 0);

    EventLog::SourceScope reviveScope("mgr_revive");
    Refresh(player);
    RandomTeleportGrindForLevel(player);
}

bool RandomPlayerbotMgr::IsBusy(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return false;

    bool legacyIdle = true;
    if (TravelTarget* target = botAI->GetAiObjectContext()->GetValue<TravelTarget*>("travel target")->Get())
        legacyIdle = target->getTravelState() == TravelState::TRAVEL_STATE_IDLE;

    NewRpgStatus const status = botAI->rpgInfo.GetStatus();
    WorldTravel::BusyInput in;
    in.Honest = botAI->IsPersistentBot();
    in.RealMaster = botAI->HasGameClientMaster();
    // An external goal (the bridge's or a group's) keeps the bot; the planner's own goals do not (WT20)
    in.HasGoal = Planner::HasExternalGoal(bot->GetGUID().GetRawValue());
    in.InCombat = bot->IsInCombat();
    in.Dead = !bot->IsAlive();
    in.Grouped = bot->GetGroup() != nullptr;
    in.InInstance = bot->FindMap() && bot->FindMap()->Instanceable();
    in.MidActivity = status == RPG_TRAVEL_FLIGHT || status == RPG_TRAVEL || status == RPG_ERRANDS;
    in.LegacyIdle = legacyIdle;
    return WorldTravel::IsBusy(in);
}

bool RandomPlayerbotMgr::IsTeleportSeen(Player* bot, WorldPosition const& dest)
{
    if (!BotKind::LivingWorld())
        return false;

    auto const pointOf = [](WorldObject const* object)
    {
        return WorldTravel::SightPoint{object->GetMapId(), object->GetPositionX(), object->GetPositionY(),
                                       object->GetPositionZ()};
    };
    float const radius = static_cast<float>(sPlayerbotAIConfig.WorldTravel.SightYards);
    WorldTravel::SightPoint const from = pointOf(bot);
    WorldTravel::SightPoint const to{dest.GetMapId(), dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ()};
    Map const* const botMap = bot->FindMap();
    for (Player* player : players)
    {
        if (!player || !WorldTravel::IsViewer(player->IsGameMaster(), player->isGMVisible()))
            continue;

        if (WorldTravel::SeesTeleport(pointOf(player), from, to, radius))
            return true;

        // GetViewpoint looks the far-sight object up in the player's map: only safe on this thread's own map
        if (!botMap || player->FindMap() != botMap)
            continue;

        WorldObject const* viewpoint = player->GetViewpoint();
        if (viewpoint && viewpoint != player && WorldTravel::SeesTeleport(pointOf(viewpoint), from, to, radius))
            return true;
    }

    return false;
}

void RandomPlayerbotMgr::RandomTeleport(Player* bot, std::vector<WorldLocation>& locs, bool hearth)
{
    // ignore when alrdy teleported or not in the world yet.
    if (bot->IsBeingTeleported() || !bot->IsInWorld())
        return;

    // no teleport / movement update when rooted.
    if (bot->IsRooted())
        return;

    // ignore when in queue for battle grounds.
    if (bot->InBattlegroundQueue())
        return;

    // ignore when in battle grounds or arena.
    if (bot->InBattleground() || bot->InArena())
        return;

    // ignore when in group (e.g. world, dungeons, raids) and leader is not a player.
    if (bot->GetGroup() && !bot->GetGroup()->IsLeader(bot->GetGUID()))
        return;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (botAI)
    {
        // ignore when in when taxi with boat/zeppelin and has players nearby
        // (read from the bot's transport: the travel layer clears UNIT_STATE_IGNORE_PATHFINDING aboard, WT70c)
        Transport const* const ridden = bot->GetTransport();
        if (ridden && !ridden->IsStaticTransport() && botAI->HasPlayerNearby())
            return;
    }

    // A busy persistent bot is never teleported (level-up, hub, city)
    bool const honest = BotKind::IsPersistentBot(bot);
    if (honest && IsBusy(bot))
        return;

    // if (sPlayerbotAIConfig.RandomBotRpgChance < 0)
    //     return;

    if (locs.empty())
    {
        LOG_DEBUG("playerbots", "Cannot teleport bot {} - no locations available", bot->GetName().c_str());
        return;
    }

    std::vector<WorldPosition> tlocs;
    for (auto& loc : locs)
        tlocs.push_back(WorldPosition(loc));
    // Do not teleport to maps disabled in config
    tlocs.erase(std::remove_if(tlocs.begin(), tlocs.end(),
                               [](WorldPosition l)
                               {
                                   std::vector<uint32>::iterator i =
                                       find(sPlayerbotAIConfig.RandomBotMaps.begin(),
                                            sPlayerbotAIConfig.RandomBotMaps.end(), l.GetMapId());
                                   return i == sPlayerbotAIConfig.RandomBotMaps.end();
                               }),
                tlocs.end());
    if (tlocs.empty())
    {
        LOG_DEBUG("playerbots", "Cannot teleport bot {} - all locations removed by filter", bot->GetName().c_str());
        return;
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "RandomTeleportByLocations");

    std::shuffle(std::begin(tlocs), std::end(tlocs), RandomEngine::Instance());
    for (uint32 i = 0; i < tlocs.size(); i++)
    {
        WorldLocation loc = tlocs[i];

        float x = loc.GetPositionX();  // + (attemtps > 0 ? urand(0, sPlayerbotAIConfig.GrindDistance) -
                                       // sPlayerbotAIConfig.GrindDistance / 2 : 0);
        float y = loc.GetPositionY();  // + (attemtps > 0 ? urand(0, sPlayerbotAIConfig.GrindDistance) -
                                       // sPlayerbotAIConfig.GrindDistance / 2 : 0);
        float z = loc.GetPositionZ();

        Map* map = sMapMgr->FindMap(loc.GetMapId(), 0);
        if (!map)
            continue;

        AreaTableEntry const* zone = sAreaTableStore.LookupEntry(map->GetZoneId(bot->GetPhaseMask(), x, y, z));
        if (!zone)
            continue;

        AreaTableEntry const* area = sAreaTableStore.LookupEntry(map->GetAreaId(bot->GetPhaseMask(), x, y, z));
        if (!area)
            continue;

        // Do not teleport to enemy zones if level is low
        if (zone->team == 4 && bot->GetTeamId() == TEAM_ALLIANCE)
            continue;

        if (zone->team == 2 && bot->GetTeamId() == TEAM_HORDE)
            continue;

        if (map->IsInWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()))
            continue;

        float ground = map->GetHeight(bot->GetPhaseMask(), x, y, z + 0.5f);
        if (ground <= INVALID_HEIGHT)
            continue;

        z = 0.05f + ground;

        // The spot must stand on the nav mesh (as grind spots do): off it a bot cannot start any move (WT10e-1). The
        // mesh query belongs to its map's thread: for another map, from a map thread, the spot stays as it is (the
        // off-mesh stuck check gets such a bot out)
        if (map == bot->FindMap() || PlayerbotThreadCheck::IsWorldThread())
        {
            NavMeshSnap::Result const snap = NavMeshSnap::Nearest(map, x, y, z, 3.0f, 50.0f);
            if (snap == NavMeshSnap::Result::None)
                continue;
            // The snap is the on-mesh test and gives x, y; the height is the floor's there, read down from above the
            // mesh's, which lies up to its height tolerance off the floor (pathing G498)
            if (snap == NavMeshSnap::Result::Found)
            {
                constexpr float SNAP_FLOOR_LIFT = 2.0f;  // yd over the mesh's height the floor is read from
                float const floorZ =
                    map->GetHeight(bot->GetPhaseMask(), x, y, z + SNAP_FLOOR_LIFT, true, 2.0f * SNAP_FLOOR_LIFT);
                z = 0.05f + (floorZ > INVALID_HEIGHT ? floorZ : z);
            }
        }

        if (!botAI->StarterLevelDistanceCheck(bot, loc, true))
            continue;

        LocaleConstant const& locale = sWorld->GetDefaultDbcLocale();
        LOG_DEBUG("playerbots",
                  "Random teleporting bot {} (level {}) to Map: {} ({}) Zone: {} ({}) Area: {} ({}) ZoneLevel: {} "
                  "AreaLevel: {} {},{},{} ({}/{} "
                  "locations)",
                  bot->GetName().c_str(), bot->GetLevel(), map->GetId(), map->GetMapName(), zone->ID,
                  zone->area_name[locale], area->ID, area->area_name[locale], zone->area_level, area->area_level, x, y,
                  z, i + 1, tlocs.size());

        // Prevent blink to be detected by visible real players: persistent bots check the bot and the destination
        // (the sight rule); the teleport is tried again at the next interval
        bool const seen =
            honest ? IsTeleportSeen(bot, WorldPosition(loc.GetMapId(), x, y, z)) : botAI->HasPlayerNearby(150.0f);
        if (seen)
        {
            LOG_DEBUG("playerbots", "Bot {} <{}>: teleport skipped, a real player would see it",
                      bot->GetGUID().GetCounter(), bot->GetName());
            break;
        }

        // A persistent bot keeps its bind: it moves it at an inn (the inn errand), not by being teleported
        if (WorldTravel::TeleportRebinds(honest, hearth))
        {
            bot->SetHomebind(loc, zone->ID);
        }

        bot->GetMotionMaster()->Clear();
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (botAI)
            botAI->Reset(true);
        bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
        bot->TeleportTo(loc.GetMapId(), x, y, z, loc.GetOrientation());
        EventLog::Honesty(bot, EventLog::HonestyKind::Teleport, EventLog::CurrentSource(), loc.GetMapId());
        bot->SendMovementFlagUpdate();

        if (pmo)
            pmo->finish();

        return;
    }

    if (pmo)
        pmo->finish();

    // LOG_ERROR("playerbots", "Cannot teleport bot {} - no locations available ({} locations)", bot->GetName().c_str(),
    //           tlocs.size());
}

void RandomPlayerbotMgr::PrepareAddclassCache()
{
    // Using accounts marked as type 2 (AddClass)
    int32 collected = 0;

    for (uint32 accountId : addClassTypeAccounts)
    {
        for (uint8 claz = CLASS_WARRIOR; claz <= CLASS_DRUID; claz++)
        {
            if (claz == 10)
                continue;

            QueryResult results = CharacterDatabase.Query(
                "SELECT guid, race FROM characters "
                "WHERE account = {} AND class = '{}' AND online = 0",
                accountId, claz);

            if (results)
            {
                do
                {
                    Field* fields = results->Fetch();
                    ObjectGuid guid = ObjectGuid(HighGuid::Player, fields[0].Get<uint32>());
                    uint32 race = fields[1].Get<uint32>();
                    bool isAlliance = race == 1 || race == 3 || race == 4 || race == 7 || race == 11;
                    addclassCache[GetTeamClassIdx(isAlliance, claz)].insert(guid);
                    collected++;
                } while (results->NextRow());
            }
        }
    }

    LOG_INFO("playerbots", ">> {} characters collected for addclass command from {} AddClass accounts.", collected, addClassTypeAccounts.size());
}

void RandomPlayerbotMgr::Init()
{
    if (sPlayerbotAIConfig.AddClassCommand)
        sRandomPlayerbotMgr.PrepareAddclassCache();

    if (sPlayerbotAIConfig.RandomBotJoinBG)
        sRandomPlayerbotMgr.LoadBattleMastersCache();

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_EVENT);
    stmt->SetData(0, std::string("add"));
    PlayerbotsDatabase.DirectExecute(stmt);
}

void RandomPlayerbotMgr::InitArenaTeams()
{
    if (sPlayerbotAIConfig.DeleteRandomBotArenaTeams)
    {
        RandomPlayerbotFactory::DeleteBotArenaTeams();
        return;
    }

    RandomPlayerbotFactory::LoadArenaTeamData();

    LOG_INFO("playerbots", "Bot arena teams: 2v2={}/{}, 3v3={}/{}, 5v5={}/{}",
             RandomPlayerbotFactory::GetBotArenaTeamCount(ARENA_TYPE_2v2), sPlayerbotAIConfig.RandomBotArenaTeam2v2Count,
             RandomPlayerbotFactory::GetBotArenaTeamCount(ARENA_TYPE_3v3), sPlayerbotAIConfig.RandomBotArenaTeam3v3Count,
             RandomPlayerbotFactory::GetBotArenaTeamCount(ARENA_TYPE_5v5), sPlayerbotAIConfig.RandomBotArenaTeam5v5Count);
}

void RandomPlayerbotMgr::RandomTeleportForLevel(Player* bot)
{
    if (bot->InBattleground())
        return;

    TeleportForLevel(bot, false);
}

// The first placement of a bot the factory just made at its level, counted as "mgr_place".
void RandomPlayerbotMgr::PlaceNewBot(Player* bot)
{
    if (bot->InBattleground())
        return;

    TeleportForLevel(bot, true);
}

void RandomPlayerbotMgr::TeleportForLevel(Player* bot, bool placing)
{
    char const* const levelTag = placing ? "mgr_place" : "mgr_level";
    char const* const cityTag = placing ? "mgr_place" : "mgr_city";
    char const* const hubTag = placing ? "mgr_place" : "mgr_hub";

    // One weighted roll across the three destination classes, so each config value is an exact
    // share of the roll (they are peers, not nested gates):
    //   quest giver   : ProbTeleToQuestGivers
    //   city/banker   : ProbTeleToBankers (level >= 10 only)
    //   innkeeper/hub : the remainder (1 - quest giver - banker); absorbs any branch that had
    //                   no destination (no valid giver, below level 10, empty city cache)
    uint32 roll = urand(0, 99);

    if (roll < sPlayerbotAIConfig.ProbTeleToQuestGivers * 100)
    {
        std::vector<WorldLocation> qlocs = sTravelMgr.GetValidQuestGiverLocations(bot);

        // Concentrated servers keep bots near players: only givers in a player zone count, and
        // otherwise the roll falls through to the hub path.
        if (!qlocs.empty() && sPlayerbotAIConfig.RandomBotConcentrateInPlayerZone)
        {
            std::vector<WorldLocation> playerZoneLocs = GetPlayerZoneTeleportLocations(qlocs, bot);
            qlocs = std::move(playerZoneLocs);
        }

        if (!qlocs.empty())
        {
            LOG_DEBUG("playerbots", "Random teleporting bot {} to a quest giver ({} candidates)",
                      bot->GetName().c_str(), qlocs.size());
            EventLog::SourceScope levelScope(levelTag);
            RandomTeleport(bot, qlocs, /*hearth=*/false);
            return;
        }
    }
    else if (bot->GetLevel() >= 10
             && roll < (sPlayerbotAIConfig.ProbTeleToQuestGivers + sPlayerbotAIConfig.ProbTeleToBankers) * 100)
    {
        std::vector<WorldLocation> locs = sTravelMgr.GetCityLocations(bot);
        if (!locs.empty())
        {
            EventLog::SourceScope cityScope(cityTag);
            RandomTeleport(bot, locs, /*hearth=*/true);
            return;
        }
    }

    std::vector<WorldLocation> locs = sTravelMgr.GetTeleportLocations(bot);

    if (sPlayerbotAIConfig.RandomBotConcentrateInPlayerZone)
    {
        std::vector<WorldLocation> playerZoneLocs = GetPlayerZoneHubLocations(locs, bot);
        if (!playerZoneLocs.empty())
            locs = std::move(playerZoneLocs);
    }

    if (!locs.empty())
    {
        EventLog::SourceScope hubScope(hubTag);
        RandomTeleport(bot, locs, false);
        return;
    }
}

// Returns the subset of teleport locations that lie in a zone currently occupied by a real
// (non-GM) player, so random bots can be gathered where players actually are. Returns an empty
// vector when no player is online or none of the locations match, letting the caller fall back
// to the default world-wide behaviour.
std::vector<WorldLocation> RandomPlayerbotMgr::GetPlayerZoneTeleportLocations(std::vector<WorldLocation> const& locs,
                                                                              Player* bot)
{
    return FilterPlayerZoneTeleportLocations(locs, bot, GetPlayerZones());
}

// Same filter for the bot's level hubs, falling back to the hubs of nearby levels.
std::vector<WorldLocation> RandomPlayerbotMgr::GetPlayerZoneHubLocations(std::vector<WorldLocation> const& hubs,
                                                                         Player* bot)
{
    std::set<std::pair<uint32, uint32>> const playerMapZones = GetPlayerZones();
    std::vector<WorldLocation> filtered = FilterPlayerZoneTeleportLocations(hubs, bot, playerMapZones);

    // Hubs are indexed only for their zone's level range; the legacy cache already includes the margin.
    if (!filtered.empty() || playerMapZones.empty() || !sPlayerbotAIConfig.EnableNewRpgStrategy)
        return filtered;

    uint32 botLevel = bot->GetLevel();
    uint32 maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    uint32 higher = sPlayerbotAIConfig.RandomBotTeleHigherLevel;
    uint32 lower = sPlayerbotAIConfig.RandomBotTeleLowerLevel;
    uint32 maxOffset = std::min(std::max(higher, lower), maxLevel);
    for (uint32 offset = 1; offset <= maxOffset; ++offset)
    {
        if (offset <= higher && botLevel > offset)
            filtered = FilterPlayerZoneTeleportLocations(sTravelMgr.GetTeleportLocations(bot, botLevel - offset), bot,
                                                         playerMapZones);

        if (filtered.empty() && offset <= lower && botLevel + offset <= maxLevel)
            filtered = FilterPlayerZoneTeleportLocations(sTravelMgr.GetTeleportLocations(bot, botLevel + offset), bot,
                                                         playerMapZones);

        if (!filtered.empty())
            break;
    }

    return filtered;
}

std::set<std::pair<uint32, uint32>> RandomPlayerbotMgr::GetPlayerZones()
{
    std::lock_guard<std::mutex> lock(_playerZonesLock);
    return _playerZones;
}

std::vector<WorldLocation> RandomPlayerbotMgr::FilterPlayerZoneTeleportLocations(
    std::vector<WorldLocation> const& locs, Player* bot, std::set<std::pair<uint32, uint32>> const& playerMapZones)
{
    std::vector<WorldLocation> filtered;
    if (playerMapZones.empty())
        return filtered;

    std::set<uint32> playerMaps;
    for (auto const& mapZone : playerMapZones)
        playerMaps.insert(mapZone.first);

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    for (WorldLocation const& loc : locs)
    {
        if (playerMaps.find(loc.GetMapId()) == playerMaps.end())
            continue;

        uint32 zoneId = sMapMgr->GetZoneId(PHASEMASK_NORMAL, loc);
        if (playerMapZones.find(std::make_pair(loc.GetMapId(), zoneId)) == playerMapZones.end())
            continue;

        // Skip enemy-faction zones, matching the check in RandomTeleport. This has to be done here:
        // the caller only falls back to normal teleporting when the filtered set is empty, so keeping
        // a hostile location would let the downstream team check drain the set and strand the bot.
        if (AreaTableEntry const* zone = sAreaTableStore.LookupEntry(zoneId))
        {
            if (zone->team == 4 && bot->GetTeamId() == TEAM_ALLIANCE)
                continue;

            if (zone->team == 2 && bot->GetTeamId() == TEAM_HORDE)
                continue;
        }

        if (std::find(sPlayerbotAIConfig.RandomBotMaps.begin(), sPlayerbotAIConfig.RandomBotMaps.end(),
                      loc.GetMapId()) == sPlayerbotAIConfig.RandomBotMaps.end())
            continue;

        if (botAI && !botAI->StarterLevelDistanceCheck(bot, loc, true))
            continue;

        filtered.push_back(loc);
    }

    return filtered;
}

// World thread only.
void RandomPlayerbotMgr::UpdatePlayerZones()
{
    std::set<std::pair<uint32, uint32>> playerMapZones;

    for (Player* player : players)
    {
        if (!player || !player->IsInWorld() || player->IsGameMaster())
            continue;

        if (!IsRealPlayer(player) && !IsSelfBot(player))
            continue;

        Map* map = player->GetMap();
        if (!map)
            continue;

        // WorldLocation has no instance id.
        if (map->Instanceable())
            continue;

        uint32 zoneId =
            map->GetZoneId(PHASEMASK_NORMAL, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
        playerMapZones.insert(std::make_pair(map->GetId(), zoneId));
    }

    std::lock_guard<std::mutex> lock(_playerZonesLock);
    _playerZones = std::move(playerMapZones);
}

void RandomPlayerbotMgr::RandomTeleportGrindForLevel(Player* bot)
{
    if (bot->InBattleground())
        return;

    std::vector<WorldLocation> locs = sTravelMgr.GetTeleportLocations(bot);
    LOG_DEBUG("playerbots", "Random teleporting bot {} for level {} ({} locations available)", bot->GetName().c_str(),
              bot->GetLevel(), locs.size());

    RandomTeleport(bot, locs);
}

void RandomPlayerbotMgr::RandomTeleport(Player* bot)
{
    if (bot->InBattleground())
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "RandomTeleport");
    std::vector<WorldLocation> locs;

    std::list<Unit*> targets;
    float range = sPlayerbotAIConfig.RandomBotTeleportDistance;
    Acore::AnyUnitInObjectRangeCheck u_check(bot, range);
    Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);

    if (!targets.empty())
    {
        for (Unit* unit : targets)
        {
            bot->UpdatePosition(*unit);
            FleeManager manager(bot, sPlayerbotAIConfig.SightDistance, 0, true);
            float rx, ry, rz;
            if (manager.CalculateDestination(&rx, &ry, &rz))
            {
                WorldLocation loc(bot->GetMapId(), rx, ry, rz);
                locs.push_back(loc);
            }
        }
    }
    else
    {
        RandomTeleportForLevel(bot);
    }

    if (pmo)
        pmo->finish();

    Refresh(bot);
}

// The event of a bot made at its level by ".playerbots population resize", until its first randomize (never expires)
constexpr char const* MadeAtLevelEvent = "made_at_level";
// The event of a bot made at its class's start level by the level-1 stream or as a retired bot's replacement, until
// its first manager pass turns it into the created mark (never expires; global progression GP14)
constexpr char const* AsPlayerEvent = "as_player";

void RandomPlayerbotMgr::MarkOrigin(uint32 bot, LifecycleRules::Origin origin)
{
    if (LifecycleRules::MarksMadeAtLevel(origin))
        SetEventValue(bot, MadeAtLevelEvent, 1, 0);
    if (LifecycleRules::MarksAsPlayer(origin))
        SetEventValue(bot, AsPlayerEvent, 1, 0);
}

// The talent spec a creation draws (PlayerbotFactory::InitTalentsTree's draw by the class's spec weights, without the
// talents), as the 1-based "specNo" value IsSpecPvp reads; the level-up's talent pick follows it (GP45)
namespace
{
uint32 DrawSpecNo(uint8 cls)
{
    uint32 sum = 0;
    for (uint32 i = 0; i < MAX_SPECNO; ++i)
        sum += sPlayerbotAIConfig.RandomClassSpecProb[cls][i];
    uint32 point = sum ? urand(1, sum) : 0;
    for (uint32 i = 0; i < MAX_SPECNO; ++i)
    {
        uint32 const weight = sPlayerbotAIConfig.RandomClassSpecProb[cls][i];
        if (point <= weight)
            return sPlayerbotAIConfig.RandomClassSpecIndex[cls][i] + 1;
        point -= weight;
    }
    return sPlayerbotAIConfig.RandomClassSpecIndex[cls][0] + 1;
}

// GP48: a Death Knight made as a player's character starts where a player stands after the start zone, with what that
// player holds (DeathKnightStartRules.h). Its gear is worn, what it replaces destroyed; its quests are rewarded without
// RewardQuest (no XP, no money: the bot stays at its level), their spells come through the core's login path (the
// mount and riding, runeforging), their reputation by the game's amounts; it is bound at an inn of its race's capital
// and teleported there. No honesty row (GP.46): this is what the start zone gives.

static_assert(DeathKnightStartRules::EbonHoldMap == MAP_EBON_HOLD);
static_assert(DeathKnightStartRules::SlotHead == EQUIPMENT_SLOT_HEAD &&
              DeathKnightStartRules::SlotChest == EQUIPMENT_SLOT_CHEST &&
              DeathKnightStartRules::SlotHands == EQUIPMENT_SLOT_HANDS &&
              DeathKnightStartRules::SlotFinger1 == EQUIPMENT_SLOT_FINGER1 &&
              DeathKnightStartRules::SlotTrinket2 == EQUIPMENT_SLOT_TRINKET2 &&
              DeathKnightStartRules::SlotBack == EQUIPMENT_SLOT_BACK &&
              DeathKnightStartRules::SlotMainHand == EQUIPMENT_SLOT_MAINHAND &&
              DeathKnightStartRules::SlotRanged == EQUIPMENT_SLOT_RANGED);

// One equipment slot's reward, unless the bot holds one of its options already (a second pass gives nothing twice)
void EquipDeathKnightGear(Player* bot, DeathKnightStartRules::Gear const& gear)
{
    for (uint32 const option : gear.options)
        if (option && bot->HasItemCount(option, 1, true))
            return;

    uint32 const item = gear.options[urand(0, DeathKnightStartRules::OptionCount(gear) - 1)];
    if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, gear.slot))
        bot->DestroyItem(INVENTORY_SLOT_BAG_0, gear.slot, true);
    // the chain's weapon is a two-hander
    if (gear.slot == EQUIPMENT_SLOT_MAINHAND && bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
        bot->DestroyItem(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND, true);

    uint16 dest = 0;
    InventoryResult const result = bot->CanEquipNewItem(gear.slot, dest, item, false);
    if (result == EQUIP_ERR_OK && bot->EquipNewItem(dest, item, true))
        return;

    LOG_ERROR("playerbots", "Bot #{} <{}>: Death Knight start: item {} not worn in slot {} (error {}), carried",
              bot->GetGUID().GetCounter(), bot->GetName(), item, gear.slot, static_cast<uint32>(result));
    bot->StoreNewItemInBestSlots(item, 1);
}

// The chain's gear, carried rewards and rewarded quests with their spells and reputation; the faction's quest last
void GrantDeathKnightStart(Player* bot)
{
    for (DeathKnightStartRules::Gear const& gear : DeathKnightStartRules::Worn)
        EquipDeathKnightGear(bot, gear);
    for (uint32 const item : DeathKnightStartRules::Carried)
        if (!bot->HasItemCount(item, 1, true))
            bot->StoreNewItemInBestSlots(item, 1);

    bool const alliance = bot->GetTeamId() == TEAM_ALLIANCE;
    for (uint32 const questId : DeathKnightStartRules::ChainQuests(bot->getRace(), alliance))
    {
        if (bot->IsQuestRewarded(questId))
            continue;

        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
        {
            LOG_ERROR("playerbots", "Bot #{} <{}>: Death Knight start: quest {} is missing from the world DB",
                      bot->GetGUID().GetCounter(), bot->GetName(), questId);
            continue;
        }

        uint16 const slot = bot->FindQuestSlot(questId);
        if (slot < bot->GetQuestLogSize())
        {
            bot->SetQuestSlot(slot, 0);
            bot->RemoveActiveQuest(questId, false);
        }

        bot->learnQuestRewardedSpells(quest);
        // learnQuestRewardedSpells leaves out a spell that teaches a trade skill (the core's guard against adding
        // profession specialties again at login); the chain's Runeforging is one: taught here, as the reward's cast
        // does it for a player
        if (SpellInfo const* reward = sSpellMgr->GetSpellInfo(static_cast<uint32>(quest->GetRewSpellCast())))
            for (SpellEffectInfo const& effect : reward->Effects)
                if (effect.Effect == SPELL_EFFECT_LEARN_SPELL && effect.TriggerSpell &&
                    !bot->HasSpell(effect.TriggerSpell))
                    bot->learnSpell(effect.TriggerSpell);

        bot->RewardReputation(quest);
        bot->SetRewardedQuest(questId);
    }
}

// The bind at an inn of the race's capital, else of the faction's capital, in front of an innkeeper of the planner's
// index the bot may use (TravelMgr's inn list holds the levelling zones' inns only); false when neither has one
bool BindDeathKnightAtCapital(Player* bot, Planner::PlannerIndexes const& indexes)
{
    bool const alliance = bot->GetTeamId() == TEAM_ALLIANCE;
    uint32 const factionZone =
        alliance ? DeathKnightStartRules::AllianceCapitalZone : DeathKnightStartRules::HordeCapitalZone;
    DeathKnightStartRules::RaceStart const* start = DeathKnightStartRules::RaceStartOf(bot->getRace());
    for (uint32 const zone : {start ? start->capitalZone : factionZone, factionZone})
    {
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(zone);
        if (!area)
            continue;

        std::vector<Planner::Service const*> inZone;
        for (Planner::Nearby const& found :
             indexes.NearestAll(Planner::ServiceKind::Innkeeper, area->mapid, 0.0f, 0.0f, 0.0f))
        {
            Planner::Service const& innkeeper = indexes.services[found.index];
            if (innkeeper.zoneId == zone &&
                bot->GetFactionReactionTo(sFactionTemplateStore.LookupEntry(innkeeper.factionTemplate), bot) >
                    REP_UNFRIENDLY)
                inZone.push_back(&innkeeper);
        }
        if (inZone.empty())
            continue;

        Planner::Service const& inn = *inZone[urand(0, inZone.size() - 1)];
        WorldLocation const spot(inn.mapId, inn.x + std::cos(inn.orientation) * WorldTravel::INN_LANDING_YARDS,
                                 inn.y + std::sin(inn.orientation) * WorldTravel::INN_LANDING_YARDS,
                                 inn.z + WorldTravel::INN_LANDING_RISE, inn.orientation + static_cast<float>(M_PI));
        bot->SetHomebind(spot, inn.areaId);
        return true;
    }

    return false;
}

// World thread (the creation passes): the teleports out of Ebon Hold tried per bot whose start has not ended
std::unordered_map<uint32, uint32> deathKnightTeleports;

// The start's steps at the bot's creation passes: the grant and the bind once, the teleport to the bind, and once the
// bot stands outside Ebon Hold its talent points (the core counts the quests' points only at login and level-up, and
// outside Ebon Hold a Death Knight has its level's, Player::CalculateTalentsPoints). Returns whether the creation may
// end: the bot is outside Ebon Hold, or it has no way out (then it plays on there, with its Death Gate)
bool GiveDeathKnightStart(Player* bot)
{
    if (bot->IsBeingTeleported())
        return false;

    uint32 const botId = bot->GetGUID().GetCounter();
    if (!bot->IsQuestRewarded(DeathKnightStartRules::FactionQuest(bot->GetTeamId() == TEAM_ALLIANCE)))
    {
        // The capital's inns come from the planner's index: while it is being built the bot waits in Ebon Hold; after
        // a failed build it gets its start unbound, as with no capital inn
        bool const ready = Planner::IndexesReady();
        if (DeathKnightStartRules::WaitsForIndex(ready, Planner::IndexesFailed()))
            return false;

        GrantDeathKnightStart(bot);
        std::shared_ptr<Planner::PlannerIndexes const> const indexes = ready ? Planner::Indexes() : nullptr;
        bool const bound = indexes && BindDeathKnightAtCapital(bot, *indexes);
        LOG_INFO("playerbots", "Bot #{} <{}>: Death Knight start given, bound at map {} area {}{}", botId,
                 bot->GetName(), bot->m_homebindMapId, bot->m_homebindAreaId, bound ? "" : " (no capital inn known)");
    }

    auto const tried = deathKnightTeleports.find(botId);
    uint32 const teleports = tried != deathKnightTeleports.end() ? tried->second : 0;
    switch (DeathKnightStartRules::NextWayOut(bot->GetMapId() == DeathKnightStartRules::EbonHoldMap,
                                              bot->m_homebindMapId == DeathKnightStartRules::EbonHoldMap, teleports))
    {
        case DeathKnightStartRules::WayOut::Outside:
            deathKnightTeleports.erase(botId);
            bot->InitTalentForLevel();
            return true;
        case DeathKnightStartRules::WayOut::NoInn:
            deathKnightTeleports.erase(botId);
            LOG_ERROR("playerbots", "Bot #{} <{}>: Death Knight start: no capital inn, it stays in Ebon Hold", botId,
                      bot->GetName());
            return true;
        case DeathKnightStartRules::WayOut::TeleportsSpent:
            deathKnightTeleports.erase(botId);
            LOG_ERROR("playerbots",
                      "Bot #{} <{}>: Death Knight start: still in Ebon Hold after {} teleports, it stays there", botId,
                      bot->GetName(), teleports);
            return true;
        case DeathKnightStartRules::WayOut::Teleport:
            break;
    }

    bot->GetMotionMaster()->Clear();
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
        botAI->Reset(true);
    bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
    if (bot->TeleportTo(bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ,
                        bot->GetOrientation()))
    {
        deathKnightTeleports[botId] = teleports + 1;
        return false;
    }

    deathKnightTeleports.erase(botId);
    LOG_ERROR("playerbots", "Bot #{} <{}>: Death Knight start: the teleport to its capital failed, it stays there",
              botId, bot->GetName());
    return true;
}
}  // namespace

bool RandomPlayerbotMgr::ProcessPersistentBot(Player* bot)
{
    using LifecycleRules::CreationStep;
    using LifecycleRules::Event;
    using LifecycleRules::Outcome;
    uint32 const botId = bot->GetGUID().GetCounter();
    // Creation happens once (upkeep WU35): the lasting created mark ends it, a played bot's made_at_level mark is
    // dropped, and a marked bot is dealt with at its first pass whatever it is doing
    bool const madeAtLevel = GetEventValue(botId, MadeAtLevelEvent) != 0;
    bool const asPlayer = GetEventValue(botId, AsPlayerEvent) != 0;
    CreationStep const step = LifecycleRules::CreationStepOf(GetEventValue(botId, LifecycleRules::CreatedEvent) != 0,
                                                             madeAtLevel, asPlayer, bot->GetTotalPlayedTime());
    // The creation, the randomize the timer gave a new character; the event it leaves guards against a second
    // randomize for the randomize time, the created mark against a second creation for good
    auto const create = [&]()
    {
        Randomize(bot);
        SetEventValue(botId, LifecycleRules::CreatedEvent, 1, 0);
        LOG_DEBUG("playerbots", "Bot #{} <{}>: created", botId, bot->GetName());
        // One row per creation, its level the amount (professions WR5c: the creation case waits for it)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "created",
                           madeAtLevel ? "made_at_level" : "new_character", static_cast<float>(bot->GetLevel()));
        uint32 const guard =
            urand(sPlayerbotAIConfig.MinRandomBotRandomizeTime, sPlayerbotAIConfig.MaxRandomBotRandomizeTime);
        ScheduleRandomize(botId, guard);
        return true;
    };
    // GP14: a bot made at its start level (the level-1 stream, a retired bot's replacement) starts as a player's
    // character: no factory call, whatever it has played. Only what the creation sets besides handouts: the talent
    // spec's draw, the created mark, the randomize event; strategies, traits, professions and profile come with every
    // login (PlayerbotMgr::OnBotLoginInternal)
    if (step == CreationStep::AsPlayer)
    {
        // GP48: a Death Knight first gets its start and leaves Ebon Hold; its creation ends at the pass that finds it
        // outside (the mark stays until then, so a stop in between gives the rest at the next pass)
        if (bot->getClass() == CLASS_DEATH_KNIGHT && !GiveDeathKnightStart(bot))
            return true;

        uint32 const specNo = DrawSpecNo(bot->getClass());
        SetValue(botId, "specNo", specNo);
        SetValue(botId, "pvpSpecNo", PlayerbotFactory::PairedPvpSpecNo(bot->getClass(), specNo - 1, botId));
        SetEventValue(botId, AsPlayerEvent, 0, 0);
        SetEventValue(botId, LifecycleRules::CreatedEvent, 1, 0);
        LOG_DEBUG("playerbots", "Bot #{} <{}>: created as a player's character", botId, bot->GetName());
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "created", "as_player",
                           static_cast<float>(bot->GetLevel()));
        uint32 const guard =
            urand(sPlayerbotAIConfig.MinRandomBotRandomizeTime, sPlayerbotAIConfig.MaxRandomBotRandomizeTime);
        ScheduleRandomize(botId, guard);
        return true;
    }
    if (step == CreationStep::DropMark)
    {
        SetEventValue(botId, MadeAtLevelEvent, 0, 0);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "created", "skipped_played",
                           static_cast<float>(bot->GetLevel()));
        return true;
    }
    if (LifecycleRules::StepsAtOnce(step, madeAtLevel) && !bot->InBattleground())
        return create();

    // only an idle bot (WorldTravel::IsBusy: also a dead one, which releases and runs back by its dead strategy)
    if (IsBusy(bot))
        return false;

    bool const creationDue = step == CreationStep::Create;

    if (!GetEventValue(botId, "randomize") && !bot->InBattleground() &&
        LifecycleRules::WhenDue(LifecycleRules::Kind::Persistent, Event::Randomize, creationDue, false) ==
            Outcome::Creation)
        return create();

    return false;
}

void RandomPlayerbotMgr::Randomize(Player* bot)
{
    if (bot->InBattleground())
        return;

    // Made at its level by ".playerbots population resize": the first randomize is a full one at that level
    if (GetEventValue(bot->GetGUID().GetCounter(), MadeAtLevelEvent))
    {
        RandomizeFirst(bot);
        return;
    }

    // a test's case bot is held still (nofactory), but its creation is its case's setup, not a refresh (the creation
    // pass writes its created row after this call: skipping it would mark an uncreated bot created)
    uint32 const botId = bot->GetGUID().GetCounter();
    if (PlayerbotAI* heldAI = GET_PLAYERBOT_AI(bot);
        heldAI && !TestConstraints::FactoryMayRun(heldAI->testConstraints) &&
        !LifecycleRules::CreationDue(GetEventValue(botId, LifecycleRules::CreatedEvent) != 0,
                                     GetEventValue(botId, MadeAtLevelEvent) != 0, bot->GetTotalPlayedTime()))
        return;

    // Upstream: reroll below level 3 (Death Knights below 56), downgrade at max level when DowngradeMaxLevelBot,
    // else incremental. Living world (H1): always incremental at the current level.
    PopulationPolicy::RandomizeDecision const decision = PopulationPolicy::DecideRandomize(
        BotKind::LivingWorld(), bot->GetLevel(), bot->getClass() == CLASS_DEATH_KNIGHT,
        sPlayerbotAIConfig.RandomBotMaxLevel, sPlayerbotAIConfig.DowngradeMaxLevelBot);

    if (decision.kept == PopulationPolicy::KeptReason::Downgrade)
        LOG_INFO("playerbots", "[Population] randomize: refused to downgrade {} from level {} (persistent)",
                 bot->GetName(), bot->GetLevel());
    else if (decision.kept == PopulationPolicy::KeptReason::Reroll)
        LOG_DEBUG("playerbots", "[Population] randomize: kept {} at level {} instead of a reroll (persistent)",
                  bot->GetName(), bot->GetLevel());

    if (decision.first)
    {
        RandomizeFirst(bot);
    }
    else
    {
        uint8 level = bot->GetLevel();
        PlayerbotFactory factory(bot, level);
        factory.Randomize(true);
        // IncreaseLevel(bot);
    }
}

void RandomPlayerbotMgr::IncreaseLevel(Player* bot)
{
    uint32 maxLevel = sPlayerbotAIConfig.RandomBotMaxLevel;
    if (maxLevel > sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "IncreaseLevel");
    uint32 lastLevel = GetValue(bot, "level");
    uint8 level = bot->GetLevel() + 1;
    if (level > maxLevel)
    {
        level = maxLevel;
    }
    if (lastLevel != level)
    {
        PlayerbotFactory factory(bot, level);
        factory.Randomize(true);
    }

    if (pmo)
        pmo->finish();
}

void RandomPlayerbotMgr::RandomizeFirst(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;

    uint32 maxLevel = sPlayerbotAIConfig.RandomBotMaxLevel;
    if (maxLevel > sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);

    // if lvl sync is enabled, max level is limited by online players lvl
    if (sPlayerbotAIConfig.SyncLevelWithPlayers)
        maxLevel = std::max(sPlayerbotAIConfig.RandomBotMinLevel,
                            std::min(playersLevel, sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL)));

    uint32 minLevel = sPlayerbotAIConfig.RandomBotMinLevel;
    if (bot->getClass() == CLASS_DEATH_KNIGHT)
    {
        maxLevel = std::max(maxLevel, sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL));
        minLevel = std::max(minLevel, sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL));
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "RandomizeFirst");

    uint32 level;

    if (sPlayerbotAIConfig.DowngradeMaxLevelBot && bot->GetLevel() >= sPlayerbotAIConfig.RandomBotMaxLevel)
    {
        if (bot->getClass() == CLASS_DEATH_KNIGHT)
            level = sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL);
        else
            level = sPlayerbotAIConfig.RandomBotMinLevel;
    }
    else
    {
        // Roll for the top or the bottom of the level range, otherwise land anywhere in between.
        float maxLevelChance = sPlayerbotAIConfig.RandomBotMaxLevelChance;
        float minLevelChance = sPlayerbotAIConfig.RandomBotMinLevelChance;
        uint32 roll = urand(1, 100);

        if (roll <= 100 * maxLevelChance)
            level = maxLevel;
        else if (roll <= 100 * (maxLevelChance + minLevelChance))
            level = minLevel;
        else
            level = urand(minLevel, maxLevel);
    }

    if (sPlayerbotAIConfig.DisableRandomLevels)
    {
        // Death knights cannot exist below the heroic starting level.
        if (bot->getClass() == CLASS_DEATH_KNIGHT)
            level = std::max(sPlayerbotAIConfig.RandomBotStartingLevel,
                             sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL));

        else
            level = sPlayerbotAIConfig.RandomBotStartingLevel;
    }

    // Made at its level by ".playerbots population resize": that level, once; the mark counts only where the
    // creation rule creates (upkeep WU35: not on a created or played bot)
    uint32 const botId = bot->GetGUID().GetCounter();
    bool const marked = GetEventValue(botId, MadeAtLevelEvent) != 0;
    bool const madeAtLevel =
        marked && LifecycleRules::CreationStepOf(GetEventValue(botId, LifecycleRules::CreatedEvent) != 0, true, false,
                                                 bot->GetTotalPlayedTime()) == LifecycleRules::CreationStep::Create;
    if (marked)
        SetEventValue(botId, MadeAtLevelEvent, 0, 0);
    if (madeAtLevel)
    {
        level = bot->GetLevel();
    }
    // Living world (H1): a re-initialisation at the current level, never a new level.
    else if (BotKind::LivingWorld() && level != bot->GetLevel())
    {
        LOG_INFO("playerbots", "[Population] RandomizeFirst: kept {} at level {} instead of {} (persistent)",
                 bot->GetName(), bot->GetLevel(), level);
        level = PopulationPolicy::FirstLevel(true, bot->GetLevel(), level);
    }

    SetValue(bot, "level", level);
    PlayerbotFactory factory(bot, level);
    factory.Randomize(false);
    // a persistent bot's first randomize is its creation, once (upkeep WU35)
    if (botAI->IsPersistentBot())
        SetEventValue(botId, LifecycleRules::CreatedEvent, 1, 0);

    uint32 randomTime =
        urand(sPlayerbotAIConfig.MinRandomBotRandomizeTime, sPlayerbotAIConfig.MaxRandomBotRandomizeTime);

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_RANDOM_BOTS);
    stmt->SetData(0, randomTime);
    stmt->SetData(1, "bot_delete");
    stmt->SetData(2, bot->GetGUID().GetCounter());
    PlayerbotsDatabase.Execute(stmt);

    // teleport to a random inn for bot level
    botAI->Reset(true);

    if (bot->GetGroup())
        botAI->LeaveOrDisbandGroup("randomize");

    if (pmo)
        pmo->finish();

    // A bot made at its level is placed once by the factory; a re-initialised persistent bot stays where it is.
    if (madeAtLevel && BotKind::LivingWorld())
        PlaceNewBot(bot);
    else
        RandomTeleportForLevel(bot);
}

void RandomPlayerbotMgr::RandomizeMin(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "RandomizeMin");
    uint32 level = sPlayerbotAIConfig.RandomBotMinLevel;
    SetValue(bot, "level", level);
    PlayerbotFactory factory(bot, level);
    factory.Randomize(false);

    uint32 randomTime =
        urand(sPlayerbotAIConfig.MinRandomBotRandomizeTime, sPlayerbotAIConfig.MaxRandomBotRandomizeTime);

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_UPD_RANDOM_BOTS);
    stmt->SetData(0, randomTime);
    stmt->SetData(1, "bot_delete");
    stmt->SetData(2, bot->GetGUID().GetCounter());
    PlayerbotsDatabase.Execute(stmt);

    // teleport to a random inn for bot level
    botAI->Reset(true);

    if (bot->GetGroup())
        botAI->LeaveOrDisbandGroup("randomize");

    if (pmo)
        pmo->finish();
}

void RandomPlayerbotMgr::Clear(Player* bot)
{
    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.ClearEverything();
}

uint32 RandomPlayerbotMgr::GetZoneLevel(uint16 mapId, float teleX, float teleY, float /*teleZ*/)
{
    uint32 maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);

    uint32 level = 0;
    QueryResult results = WorldDatabase.Query(
        "SELECT AVG(t.minlevel) minlevel, AVG(t.maxlevel) maxlevel FROM creature c "
        "INNER JOIN creature_template t ON c.id = t.entry WHERE map = {} AND minlevel > 1 AND ABS(position_x - {}) < "
        "{} AND ABS(position_y - {}) < {}",
        mapId, teleX, sPlayerbotAIConfig.RandomBotTeleportDistance / 2, teleY,
        sPlayerbotAIConfig.RandomBotTeleportDistance / 2);

    if (results)
    {
        Field* fields = results->Fetch();
        uint8 minLevel = fields[0].Get<uint8>();
        uint8 maxLevel = fields[1].Get<uint8>();
        level = urand(minLevel, maxLevel);
        if (level > maxLevel)
            level = maxLevel;
    }
    else
    {
        level = urand(1, maxLevel);
    }

    return level;
}

void RandomPlayerbotMgr::Refresh(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;

    // nofactory holds a bot still, but not the creation of an uncreated one (Randomize)
    uint32 const botId = bot->GetGUID().GetCounter();
    if (!TestConstraints::FactoryMayRun(botAI->testConstraints) &&
        !LifecycleRules::CreationDue(GetEventValue(botId, LifecycleRules::CreatedEvent) != 0,
                                     GetEventValue(botId, MadeAtLevelEvent) != 0, bot->GetTotalPlayedTime()))
        return;

    if (bot->isDead())
    {
        bot->ResurrectPlayer(1.0f);
        bot->SpawnCorpseBones();
        botAI->ResetStrategies(false);
    }

    // if (sPlayerbotAIConfig.DisableRandomLevels)
    //     return;

    if (bot->InBattleground())
        return;

    LOG_DEBUG("playerbots", "Refreshing bot {} <{}>", bot->GetGUID().ToString().c_str(), bot->GetName().c_str());

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_RNDBOT, "Refresh");

    botAI->Reset();

    bot->DurabilityRepairAll(false, 1.0f, false);
    bot->SetFullHealth();
    WorldPvp::SetRealmFlag(bot);
    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.Refresh();

    if (bot->GetMaxPower(POWER_MANA) > 0)
        bot->SetPower(POWER_MANA, bot->GetMaxPower(POWER_MANA));

    if (bot->GetMaxPower(POWER_ENERGY) > 0)
        bot->SetPower(POWER_ENERGY, bot->GetMaxPower(POWER_ENERGY));

    uint32 money = bot->GetMoney();
    bot->SetMoney(money + 500 * sqrt(urand(1, bot->GetLevel() * 5)));

    if (bot->GetGroup())
        botAI->LeaveOrDisbandGroup("refresh");

    if (pmo)
        pmo->finish();
}

bool RandomPlayerbotMgr::IsRandomBot(Player* bot)
{
    if (bot && GET_PLAYERBOT_AI(bot))
    {
        if (IsSelfBot(bot))
            return false;
    }
    if (bot)
    {
        return IsRandomBot(bot->GetGUID().GetCounter());
    }

    return false;
}

bool RandomPlayerbotMgr::IsRandomBot(ObjectGuid::LowType bot)
{
    ObjectGuid guid = ObjectGuid::Create<HighGuid::Player>(bot);
    if (!sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(guid)))
        return false;

    return currentBots.contains(bot);
}

bool RandomPlayerbotMgr::IsAddclassBot(Player* bot)
{
    if (bot && GET_PLAYERBOT_AI(bot))
    {
        if (IsSelfBot(bot))
            return false;
    }
    if (bot)
    {
        return IsAddclassBot(bot->GetGUID().GetCounter());
    }

    return false;
}

// From memory only: map threads ask too. The account list changes only on the world thread (AssignAccountTypes)
bool RandomPlayerbotMgr::IsAddclassBot(ObjectGuid::LowType bot)
{
    uint32 const accountId = sCharacterCache->GetCharacterAccountIdByGuid(ObjectGuid::Create<HighGuid::Player>(bot));
    return accountId && IsAddClassAccount(accountId);
}

void RandomPlayerbotMgr::LadderLogout(uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("RandomPlayerbotMgr::LadderLogout");
    SetEventValue(bot, "add", 0, 0);
    currentBots.erase(bot);
    ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(bot);
    if (GetPlayerBot(guid))
        LogoutPlayerBot(guid);
}

void RandomPlayerbotMgr::LadderLogin(uint32 bot, bool overCap)
{
    PLAYERBOT_CHECK_WORLD_THREAD("RandomPlayerbotMgr::LadderLogin");
    if (currentBots.contains(bot))
        return;

    // At the cap: AddRandomBots logs the bot in later like any other random bot
    bool const atCap = currentBots.size() >= GetMaxAllowedBotCount();
    if (atCap && !overCap)
        return;

    SetEventValue(bot, "add", 1, YEAR);
    currentBots.insert(bot);
    if (!atCap)
        return;

    // The login loop takes no new bot at the cap: this one logs in now
    LOG_INFO("playerbots", "Ladder: bot #{} logs in over the bot cap ({}/{}) for a short stay", bot, currentBots.size(),
             GetMaxAllowedBotCount());
    ProcessBot(bot);
}

void RandomPlayerbotMgr::GetBots()
{
    if (!currentBots.empty())
        return;

    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_OWNER_AND_EVENT);
    stmt->SetData(0, 0);
    stmt->SetData(1, "add");
    uint32 maxAllowedBotCount = GetEventValue(0, "bot_count");
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 bot = fields[0].Get<uint32>();
            if (GetEventValue(bot, "add") && !LadderMgr::Instance().IsAway(bot))
                currentBots.insert(bot);

            if (currentBots.size() >= maxAllowedBotCount)
                break;
        } while (result->NextRow());
    }
}

std::vector<uint32> RandomPlayerbotMgr::GetBgBots(uint32 bracket)
{
    // if (!currentBgBots.empty()) return currentBgBots;

    std::vector<uint32> BgBots;

    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_EVENT_AND_VALUE);
    stmt->SetData(0, "bg");
    stmt->SetData(1, bracket);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 bot = fields[0].Get<uint32>();
            BgBots.push_back(bot);
        } while (result->NextRow());
    }

    return BgBots;
}

void RandomPlayerbotMgr::LoadEvents(uint32 bot, bool lazy)
{
    if (lazy && !PlayerbotThreadCheck::IsWorldThread())
    {
        // Synchronous DB query on a map thread: the bot's events were not preloaded at login.
        uint32 const loads = ++_offThreadEventLoads;
        PLAYERBOT_CHECK_WORLD_THREAD("RandomPlayerbotMgr event cache lazy load");
        if (sPlayerbotAIConfig.Lone.DebugThreadChecks)
            LOG_ERROR("playerbots", "Event cache: off-thread load #{} for bot {}", loads, bot);
    }

    // Query into a local without the lock
    std::unordered_map<std::string, CachedEvent> events;

    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_OWNER_AND_BOT);
    stmt->SetData(0, 0);
    stmt->SetData(1, bot);

    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();

            CachedEvent e;
            e.value = fields[1].Get<uint32>();
            e.lastChangeTime = fields[2].Get<uint32>();
            e.validIn = fields[3].Get<uint32>();
            e.data = fields[4].Get<std::string>();

            events.emplace(fields[0].Get<std::string>(), std::move(e));
        } while (result->NextRow());
    }

    // The rows under the writes made before this load (their commits may not have reached the DB yet); a cache another
    // load completed first keeps its events
    std::lock_guard<std::mutex> guard(_eventCacheLock);
    BotEventCacheRules::MergeLoad(eventCache[bot], std::move(events));
}

void RandomPlayerbotMgr::PreloadEvents(uint32 bot)
{
    {
        std::lock_guard<std::mutex> guard(_eventCacheLock);
        auto it = eventCache.find(bot);
        if (it != eventCache.end() && it->second.loaded)
            return;
    }

    LoadEvents(bot, false);
}

// Called with _eventCacheLock held; copies the event's value and/or data when the event exists and has not expired.
void RandomPlayerbotMgr::CopyEventLocked(BotEventCache& cache, std::string const& event, uint32* value,
                                         std::string* data)
{
    auto it = cache.events.find(event);
    if (it == cache.events.end())
        return;

    CachedEvent const& e = it->second;

    // remove expired events; a bot's talent build, its loadouts stamps (loadouts WLO2) and a test server's PvP spent
    // totals (WLO.15) never expire
    if (e.validIn && (NowSeconds() - e.lastChangeTime) >= e.validIn && event != "specNo" && event != "specLink" &&
        event != "pvpSpecNo" && event != LoadoutRules::SecondGroupEvent && event != LoadoutRules::StampEvent[0] &&
        event != LoadoutRules::StampEvent[1] && event != LoadoutGrantRules::SpentEvent[0] &&
        event != LoadoutGrantRules::SpentEvent[1])
    {
        cache.events.erase(it);
        return;
    }

    if (value)
        *value = e.value;

    if (data)
        *data = e.data;
}

void RandomPlayerbotMgr::ReadEvent(uint32 bot, std::string const& event, uint32* value, std::string* data)
{
    {
        std::lock_guard<std::mutex> guard(_eventCacheLock);
        auto it = eventCache.find(bot);
        if (it != eventCache.end() && it->second.loaded)
        {
            CopyEventLocked(it->second, event, value, data);
            return;
        }
    }

    // Not cached yet (lazy fallback): load without the lock, then read what is cached now
    LoadEvents(bot, true);

    std::lock_guard<std::mutex> guard(_eventCacheLock);
    auto it = eventCache.find(bot);
    if (it != eventCache.end())
        CopyEventLocked(it->second, event, value, data);
}

bool RandomPlayerbotMgr::IsSpecPvp(uint32 bot, uint8 cls)
{
    uint32 stored = GetValue(bot, "specNo");
    if (!stored)
        return false;
    uint32 specIndex = stored - 1;
    std::string const& name = sPlayerbotAIConfig.PremadeSpecName[cls][specIndex];
    return !name.empty() && name.find("pvp") != std::string::npos;
}

uint32 RandomPlayerbotMgr::GetEventValue(uint32 bot, std::string const& event)
{
    uint32 value = 0;
    ReadEvent(bot, event, &value, nullptr);
    return value;
}

std::string RandomPlayerbotMgr::GetEventData(uint32 bot, std::string const& event)
{
    std::string data;
    ReadEvent(bot, event, nullptr, &data);
    return data;
}

void RandomPlayerbotMgr::ForgetBot(uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("RandomPlayerbotMgr::ForgetBot");
    {
        std::lock_guard<std::mutex> guard(_eventCacheLock);
        eventCache.erase(bot);
    }

    currentBots.erase(bot);
}

uint32 RandomPlayerbotMgr::SetEventValue(uint32 bot, std::string const& event, uint32 value, uint32 validIn,
                                         std::string const& data)
{
    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();

    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_OWNER_AND_EVENT);
    stmt->SetData(0, 0);
    stmt->SetData(1, bot);
    stmt->SetData(2, event.c_str());
    trans->Append(stmt);

    if (value)
    {
        stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_RANDOM_BOTS);
        stmt->SetData(0, 0);
        stmt->SetData(1, bot);
        stmt->SetData(2, NowSeconds());
        stmt->SetData(3, validIn);
        stmt->SetData(4, event.c_str());
        stmt->SetData(5, value);

        if (!data.empty())
            stmt->SetData(6, data.c_str());
        else
            stmt->SetData(6);  // NULL

        trans->Append(stmt);
    }

    PlayerbotsDatabase.CommitTransaction(trans);

    // Update in-memory cache: value 0 erases (an empty event). A cache never loaded stays so (the write is kept until
    // the load), else a login mark written first would hide the bot's other events from its login
    CachedEvent e;
    if (value)
    {
        e.value = value;
        e.lastChangeTime = NowSeconds();
        e.validIn = validIn;
        e.data = data;
    }

    std::lock_guard<std::mutex> guard(_eventCacheLock);
    BotEventCacheRules::Write(eventCache[bot], event, e);
    return value;
}

uint32 RandomPlayerbotMgr::GetValue(uint32 bot, std::string const& type) { return GetEventValue(bot, type); }

uint32 RandomPlayerbotMgr::GetValue(Player* bot, std::string const& type)
{
    return GetValue(bot->GetGUID().GetCounter(), type);
}

std::string RandomPlayerbotMgr::GetData(uint32 bot, std::string const& type) { return GetEventData(bot, type); }

void RandomPlayerbotMgr::SetValue(uint32 bot, std::string const& type, uint32 value, std::string const& data)
{
    SetEventValue(bot, type, value, DAY, data);
}

void RandomPlayerbotMgr::SetValue(Player* bot, std::string const& type, uint32 value, std::string const& data)
{
    SetValue(bot->GetGUID().GetCounter(), type, value, data);
}

bool RandomPlayerbotMgr::HandlePlayerbotConsoleCommand(ChatHandler* /*handler*/, char const* args)
{
    if (!sPlayerbotAIConfig.Enabled)
    {
        LOG_ERROR("playerbots", "Playerbots system is currently disabled!");
        return false;
    }

    if (!args || !*args)
    {
        LOG_ERROR("playerbots",
                  "Usage: rndbot stats/queststats/questdump/update/reset/init/refresh/add/remove/history/login");
        return false;
    }

    std::string const cmd = args;

    if (cmd == "reset")
    {
        PlayerbotsDatabase.Execute(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_RANDOM_BOTS));
        {
            std::lock_guard<std::mutex> guard(sRandomPlayerbotMgr._eventCacheLock);
            sRandomPlayerbotMgr.eventCache.clear();
        }
        LOG_INFO("playerbots", "Random bots were reset for all players. Please restart the Server.");
        return true;
    }

    if (cmd == "stats")
    {
        sRandomPlayerbotMgr.PrintStats();
        // activatePrintStatsThread();
        return true;
    }

    if (cmd == "queststats")
    {
        sRandomPlayerbotMgr.PrintQuestStats();
        return true;
    }

    if (cmd == "questdump")
    {
        sRandomPlayerbotMgr.ExportQuestStatsToJson();
        return true;
    }

    if (cmd == "reload")
    {
        sPlayerbotAIConfig.Initialize();
        return true;
    }

    if (cmd == "update")
    {
        sRandomPlayerbotMgr.UpdateAIInternal(0);
        return true;
    }

    // "history [name]": the starting history, once, for the online persistent random bots (WT.3)
    if (cmd == "history" || cmd.rfind("history ", 0) == 0)
    {
        if (!BotKind::LivingWorld())
        {
            LOG_ERROR("playerbots", "rndbot history: only in a living world (not the arena role, not ArenaOnly)");
            return false;
        }

        std::string const name = cmd.size() > 8 ? cmd.substr(8) : std::string();
        uint32 changed = 0;
        uint32 unchanged = 0;
        uint32 skipped = 0;
        for (auto itr = sRandomPlayerbotMgr.GetPlayerBotsBegin(); itr != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++itr)
        {
            Player* bot = itr->second;
            // A bot with a real master is left to that player (WT.15)
            if (!bot || !bot->IsInWorld() || !BotKind::KeepsPossessions(bot))
                continue;

            if (!name.empty() && bot->GetName() != name)
                continue;

            if (bot->InBattleground() || bot->InArena())
            {
                LOG_INFO("playerbots", "[History] {} skipped: in a battleground or arena", bot->GetName());
                ++skipped;
                continue;
            }

            PlayerbotFactory factory(bot, bot->GetLevel());
            if (!factory.ApplyStartingHistory())
            {
                ++unchanged;
                continue;
            }

            bot->SaveToDB(false, false);
            ++changed;
        }

        LOG_INFO("playerbots", "[History] rndbot history: {} bots changed, {} unchanged, {} skipped", changed,
                 unchanged, skipped);
        return true;
    }

    // "login <guid> [<guid> ..]": a test run logs in exactly the random bots it uses (the hub's scenario.js starts the
    // server with MinRandomBots = MaxRandomBots = 0, so none logs in by itself, and Init drops every earlier "add"
    // mark). The bot count follows the bots marked to log in (Min = Max = their number), so neither the login loop's
    // cap nor the trim turns one away, and each logs in now, not at a later login tick. Reply "RNDBOT login: <n>
    // logging in, <n> already in, <n> refused, <n> marked"
    if (cmd.rfind("login ", 0) == 0)
    {
        RandomPlayerbotMgr& mgr = sRandomPlayerbotMgr;
        std::vector<uint32> added;
        uint32 known = 0;
        uint32 refused = 0;
        for (std::string_view const word : Acore::Tokenize(std::string_view(cmd).substr(6), ' ', false))
        {
            uint32 const bot = Acore::StringTo<uint32>(word).value_or(0);
            ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(bot);
            if (!bot || !sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(guid)))
            {
                ++refused;
                continue;
            }

            if (mgr.currentBots.contains(bot))
            {
                ++known;
                continue;
            }

            mgr.SetEventValue(bot, "add", 1, YEAR);
            mgr.currentBots.insert(bot);
            added.push_back(bot);
        }

        uint32 const marked = mgr.currentBots.size();
        sPlayerbotAIConfig.MinRandomBots = std::max(sPlayerbotAIConfig.MinRandomBots, marked);
        sPlayerbotAIConfig.MaxRandomBots = std::max(sPlayerbotAIConfig.MaxRandomBots, marked);
        for (uint32 const bot : added)
            mgr.ProcessBot(bot);

        LOG_INFO("playerbots", "RNDBOT login: {} logging in, {} already in, {} refused, {} marked", added.size(), known,
                 refused, marked);
        return true;
    }

    std::map<std::string, ConsoleCommandHandler> handlers;
    // handlers["initmin"] = &RandomPlayerbotMgr::RandomizeMin;
    handlers["init"] = &RandomPlayerbotMgr::RandomizeFirst;
    handlers["clear"] = &RandomPlayerbotMgr::Clear;
    handlers["levelup"] = handlers["level"] = &RandomPlayerbotMgr::IncreaseLevel;
    handlers["refresh"] = &RandomPlayerbotMgr::Refresh;
    handlers["teleport"] = &RandomPlayerbotMgr::RandomTeleportForLevel;
    // handlers["rpg"] = &RandomPlayerbotMgr::RandomTeleportForRpg;
    handlers["revive"] = &RandomPlayerbotMgr::Revive;
    handlers["grind"] = &RandomPlayerbotMgr::RandomTeleport;
    handlers["change_strategy"] = &RandomPlayerbotMgr::ChangeStrategy;

    for (std::map<std::string, ConsoleCommandHandler>::iterator j = handlers.begin(); j != handlers.end(); ++j)
    {
        std::string const prefix = j->first;
        if (cmd.find(prefix) != 0)
            continue;

        // The whole word: "level" is not the command of a "levelup" line
        if (cmd.size() > prefix.size() && std::isalpha(static_cast<unsigned char>(cmd[prefix.size()])))
            continue;

        std::string const name = cmd.size() > prefix.size() + 1 ? cmd.substr(1 + prefix.size()) : "%";

        std::vector<uint32> botIds;
        for (std::vector<uint32>::iterator i = sPlayerbotAIConfig.RandomBotAccounts.begin();
             i != sPlayerbotAIConfig.RandomBotAccounts.end(); ++i)
        {
            uint32 account = *i;
            if (QueryResult results = CharacterDatabase.Query(
                    "SELECT guid FROM characters WHERE account = {} AND name like '{}'", account, name.c_str()))
            {
                do
                {
                    Field* fields = results->Fetch();

                    uint32 botId = fields[0].Get<uint32>();
                    ObjectGuid guid = ObjectGuid::Create<HighGuid::Player>(botId);
                    if (!sRandomPlayerbotMgr.IsRandomBot(guid.GetCounter()))
                    {
                        continue;
                    }
                    Player* bot = ObjectAccessor::FindPlayer(guid);
                    if (!bot)
                        continue;

                    botIds.push_back(botId);
                } while (results->NextRow());
            }
        }

        if (botIds.empty())
        {
            LOG_INFO("playerbots", "Nothing to do");
            return false;
        }

        uint32 processed = 0;
        for (std::vector<uint32>::iterator i = botIds.begin(); i != botIds.end(); ++i)
        {
            ObjectGuid guid = ObjectGuid::Create<HighGuid::Player>(*i);
            Player* bot = ObjectAccessor::FindPlayer(guid);
            if (!bot)
                continue;

            LOG_INFO("playerbots", "[{}/{}] Processing command {} for bot {}", processed++, botIds.size(), cmd.c_str(),
                     bot->GetName().c_str());

            // A persistent bot is not given upstream's lifecycle (LifecycleRules::ConsoleAllowed): these commands
            // refuse it. The table's key decides
            LifecycleRules::ConsoleCommand command;
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (botAI && botAI->IsPersistentBot() && LifecycleRules::ConsoleCommandOf(prefix, command) &&
                !LifecycleRules::ConsoleAllowed(command, LifecycleRules::Kind::Persistent))
            {
                LOG_INFO("playerbots", "rndbot {}: not run for {}, a persistent bot", prefix, bot->GetName());
                std::string const reason = "rndbot_" + prefix;
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "refused", reason, 0.0f);
                continue;
            }

            ConsoleCommandHandler handler = j->second;
            (sRandomPlayerbotMgr.*handler)(bot);
        }

        return true;
    }

    // std::vector<std::string> messages = sRandomPlayerbotMgr.HandlePlayerbotCommand(args);
    // for (std::vector<std::string>::iterator i = messages.begin(); i != messages.end(); ++i)
    // {
    //     LOG_INFO("playerbots", "{}", i->c_str());
    // }
    return true;
}

void RandomPlayerbotMgr::HandleCommand(uint32 type, std::string const text, Player* fromPlayer, std::string channelName)
{
    for (PlayerBotMap::const_iterator it = GetPlayerBotsBegin(); it != GetPlayerBotsEnd(); ++it)
    {
        Player* const bot = it->second;
        if (!bot)
            continue;

        if (!channelName.empty())
        {
            if (ChannelMgr* cMgr = ChannelMgr::forTeam(bot->GetTeamId()))
            {
                Channel* chn = cMgr->GetChannel(channelName, bot);
                if (!chn)
                    continue;
            }
        }

        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            botAI->HandleCommand(type, text, fromPlayer);
    }
}

void RandomPlayerbotMgr::OnPlayerLogout(Player* player)
{
    StarterMgr::Instance().OnLogout(player);
    DisablePlayerBot(player->GetGUID());

    for (PlayerBotMap::const_iterator it = GetPlayerBotsBegin(); it != GetPlayerBotsEnd(); ++it)
    {
        Player* const bot = it->second;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (botAI && player == botAI->GetMaster())
        {
            botAI->SetMaster(nullptr);
            if (!bot->InBattleground())
            {
                botAI->ResetStrategies();
            }
        }
    }

    std::vector<Player*>::iterator i = std::find(players.begin(), players.end(), player);
    if (i != players.end())
    {
        ReachCounter::BotSharedWrite(ReachCounter::BotSharedPlayers);
        players.erase(i);
    }
}

void RandomPlayerbotMgr::OnBotLoginInternal(Player* const bot)
{
    if (_isBotLogging)
    {
        LOG_INFO("playerbots", "{}/{} Bot {} logged in", playerBots.size(),
                 sRandomPlayerbotMgr.GetMaxAllowedBotCount(), bot->GetName().c_str());

        if (playerBots.size() == sRandomPlayerbotMgr.GetMaxAllowedBotCount())
        {
            _isBotLogging = false;
        }
    }

    // Run guild recovery/assignment at login to handle empty guild tables after restart.
    if (sPlayerbotAIConfig.RandomBotGuildCount > 0)
    {
        PlayerbotFactory factory(bot, bot->GetLevel());
        factory.InitGuild();
    }

    RandomPlayerbotFactory::AssignBotToArenaTeam(bot);

    if (sPlayerbotAIConfig.RandomBotFixedLevel)
    {
        bot->SetPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
    }
    else
    {
        bot->RemovePlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
    }

    // Loadouts WLO2: a random bot's talent groups, before the strategies, which follow the talents: the second group
    // set up once (WLO1b), then one reset rule per group (its stamp against the build it should have; GP45's era reset
    // is its reason era). WLO3: first the context swap, so a bot that logged out on a battleground map (group 2
    // active) logs in outside it on group 1 and the reset rule, which waits while group 2 is active, runs at once
    // WLO4: its stored items first, a data load that waits for nothing
    if (IsRandomBot(bot))
    {
        LoadoutStore::LoadFor(bot);
        Loadout::ForgetDisplay(bot);  // WLO9: a show lives in memory only; the swap below takes a worn set off
        Loadout::Converge(bot, -1, 0, false);
        PlayerbotFactory factory(bot, bot->GetLevel());
        factory.CheckTalentGroups();
    }
}

void RandomPlayerbotMgr::OnPlayerLogin(Player* player)
{
    uint32 botsNearby = 0;

    for (PlayerBotMap::const_iterator it = GetPlayerBotsBegin(); it != GetPlayerBotsEnd(); ++it)
    {
        Player* const bot = it->second;
        if (player == bot /* || GET_PLAYERBOT_AI(player)*/)  // TEST
            continue;

        Cell playerCell(player->GetPositionX(), player->GetPositionY());
        Cell botCell(bot->GetPositionX(), bot->GetPositionY());

        // if (playerCell == botCell)
        // botsNearby++;

        Group* group = bot->GetGroup();
        if (!group)
            continue;

        for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
        {
            Player* member = gref->GetSource();
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            // Groups-2 GR12a: a random bot takes no master, not from a real player either (CompanyRules::TakesMaster)
            if (botAI && member == player && CompanyRules::TakesMaster(GroupPurposeMgr::WhoIs(bot)) &&
                (!botAI->GetMaster() || GET_PLAYERBOT_AI(botAI->GetMaster())))
            {
                if (!bot->InBattleground())
                {
                    botAI->SetMaster(player);
                    botAI->ResetStrategies();
                    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "hello", "Hello", {}));
                }

                break;
            }
        }
    }

    if (botsNearby > 100 && false)
    {
        WorldPosition botPos(player);

        // botPos.GetReachableRandomPointOnGround(player, sPlayerbotAIConfig.ReactDistance * 2, true);

        // player->TeleportTo(botPos);
        // player->Relocate(botPos.coord_x, botPos.coord_y, botPos.coord_z, botPos.orientation);

        if (!player->GetFactionTemplateEntry())
        {
            botPos.GetReachableRandomPointOnGround(player, sPlayerbotAIConfig.ReactDistance * 2, true);
        }
        else
        {
            std::vector<TravelDestination*> dests = TravelMgr::instance().getRpgTravelDestinations(player, true, true, 200000.0f);

            do
            {
                RpgTravelDestination* dest = (RpgTravelDestination*)dests[urand(0, dests.size() - 1)];
                CreatureTemplate const* cInfo = dest->GetCreatureTemplate();
                if (!cInfo)
                    continue;

                FactionTemplateEntry const* factionEntry = sFactionTemplateStore.LookupEntry(cInfo->faction);
                ReputationRank reaction = Unit::GetFactionReactionTo(player->GetFactionTemplateEntry(), factionEntry);

                if (reaction > REP_NEUTRAL && dest->nearestPoint(&botPos)->GetMapId() == player->GetMapId())
                {
                    botPos = *dest->nearestPoint(&botPos);
                    break;
                }
            } while (true);
        }

        player->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
        player->TeleportTo(botPos);
        EventLog::Honesty(player, EventLog::HonestyKind::Teleport, "mgr_to_player", botPos.GetMapId());

        // player->Relocate(botPos.getX(), botPos.getY(), botPos.getZ(), botPos.getO());
    }

    if (IsRandomBot(player))
    {
        // ObjectGuid::LowType guid = player->GetGUID().GetCounter(); //not used, conditional could be rewritten for
        // simplicity. line marked for removal.
        WorldPvp::SetRealmFlag(player);
    }
    else
    {
        ReachCounter::BotSharedWrite(ReachCounter::BotSharedPlayers);
        players.push_back(player);
        StarterMgr::Instance().OnLogin(player);
        LOG_DEBUG("playerbots", "Including non-random bot player {} into random bot update", player->GetName().c_str());
    }
}

void RandomPlayerbotMgr::OnPlayerLoginError(uint32 bot)
{
    SetEventValue(bot, "add", 0, 0);
    currentBots.erase(bot);
}

Player* RandomPlayerbotMgr::GetRandomPlayer()
{
    if (players.empty())
        return nullptr;

    uint32 index = urand(0, players.size() - 1);
    return players[index];
}

void RandomPlayerbotMgr::PrintStats()
{
    printStatsTimer = GetEpochTime().count();
    LOG_INFO("playerbots", "Random Bots Stats: {} online", playerBots.size());
    LOG_INFO("playerbots", "Event cache: {} loads off the world thread", _offThreadEventLoads.load());
    PlayerbotWorldThreadProcessor::Statistics const opStats = PlayerbotWorldThreadProcessor::instance().GetStatistics();
    LOG_INFO("playerbots", "World thread operations: {} processed, {} failed, {} skipped, {} queued (max {})",
             opStats.totalOperationsProcessed, opStats.totalOperationsFailed, opStats.totalOperationsSkipped,
             opStats.currentQueueSize, opStats.maxQueueSize);

    std::map<uint8, uint32> alliance, horde;
    for (uint32 i = 0; i < 10; ++i)
    {
        alliance[i] = 0;
        horde[i] = 0;
    }

    std::map<uint8, uint32> perRace;
    std::map<uint8, uint32> perClass;

    std::map<uint8, uint32> lvlPerRace;
    std::map<uint8, uint32> lvlPerClass;
    for (uint8 race = RACE_HUMAN; race < sRaceMgr->GetMaxRaces(); ++race)
    {
        perRace[race] = 0;
        lvlPerRace[race] = 0;
    }

    for (uint8 cls = CLASS_WARRIOR; cls < MAX_CLASSES; ++cls)
    {
        perClass[cls] = 0;
        lvlPerClass[cls] = 0;
    }

    uint32 dps = 0;
    uint32 heal = 0;
    uint32 tank = 0;
    uint32 active = 0;
/*    uint32 update = 0;
    uint32 randomize = 0;
    uint32 teleport = 0;
    uint32 changeStrategy = 0;*/
    uint32 dead = 0;
    uint32 combat = 0;
    // uint32 revive = 0; //not used, line marked for removal.
    uint32 inFlight = 0;
    uint32 moving = 0;
    uint32 mounted = 0;
    uint32 inBg = 0;
    uint32 rest = 0;
    uint32 engine_noncombat = 0;
    uint32 engine_combat = 0;
    uint32 engine_dead = 0;
    std::unordered_map<NewRpgStatus, int> rpgStatusCount;
    // static NewRpgStatistic rpgStasticTotal;
    std::unordered_map<uint32, int> zoneCount;
    uint8 maxBotLevel = 0;
    for (PlayerBotMap::iterator i = playerBots.begin(); i != playerBots.end(); ++i)
    {
        Player* bot = i->second;
        if (IsAlliance(bot->getRace()))
            ++alliance[bot->GetLevel()];
        else
            ++horde[bot->GetLevel()];
        maxBotLevel = std::max(maxBotLevel, bot->GetLevel());

        ++perRace[bot->getRace()];
        ++perClass[bot->getClass()];

        lvlPerClass[bot->getClass()] += bot->GetLevel();
        lvlPerRace[bot->getRace()] += bot->GetLevel();

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI)
        {
            LOG_ERROR("playerbots", "Player/Bot {} is registered in sRandomPlayerbotMgr playerBots and has no bot AI!", bot->GetName().c_str());
            continue;
        }

        if (botAI->AllowActive(ALL_ACTIVITY))
            ++active;
        /* TODO: Review statistics on rpg merge
        if (botAI->GetAiObjectContext()->GetValue<bool>("random bot update")->Get())
            ++update;

        uint32 botId = bot->GetGUID().GetCounter();
        if (!GetEventValue(botId, "randomize"))
            ++randomize;

        if (!GetEventValue(botId, "teleport"))
            ++teleport;

        if (!GetEventValue(botId, "change_strategy"))
            ++changeStrategy;
        */
        if (bot->isDead())
        {
            ++dead;
            // if (!GetEventValue(botId, "dead"))
            //++revive;
        }
        if (bot->IsInCombat())
            ++combat;

        if (bot->isMoving())
            ++moving;

        if (bot->IsInFlight())
            ++inFlight;

        if (bot->IsMounted())
            ++mounted;

        if (bot->InBattleground() || bot->InArena())
            ++inBg;

        if (bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING))
            ++rest;

        if (botAI->GetState() == BOT_STATE_NON_COMBAT)
            ++engine_noncombat;

        else if (botAI->GetState() == BOT_STATE_COMBAT)
            ++engine_combat;

        else
            ++engine_dead;

        if (PlayerbotAI::IsHeal(bot, false))
            ++heal;

        else if (PlayerbotAI::IsTank(bot, false))
            ++tank;

        else
            ++dps;

        zoneCount[bot->GetZoneId()]++;

        if (sPlayerbotAIConfig.EnableNewRpgStrategy)
        {
            rpgStatusCount[botAI->rpgInfo.GetStatus()]++;
            rpgStasticTotal += botAI->rpgStatistic;
            botAI->rpgStatistic = NewRpgStatistic();
        }
    }

    LOG_INFO("playerbots", "Bots level:");
    // uint32 maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    uint32_t currentAlliance = 0, currentHorde = 0;
    uint32_t step = std::max(1, static_cast<int>((maxBotLevel + 4) / 8));
    uint32_t from = 1;

    for (uint8 i = 1; i <= maxBotLevel; ++i)
    {
        currentAlliance += alliance[i];
        currentHorde += horde[i];

        if (((i + 1) % step == 0) || i == maxBotLevel)
        {
            if (currentAlliance || currentHorde)
                LOG_INFO("playerbots", "    {}..{}: {} alliance, {} horde", from, i, currentAlliance, currentHorde);
            currentAlliance = 0;
            currentHorde = 0;
            from = i + 1;
        }
    }

    LOG_INFO("playerbots", "Bots race:");
    for (uint8 race = RACE_HUMAN; race < sRaceMgr->GetMaxRaces(); ++race)
    {
        if (perRace[race])
        {
            uint32 lvl = lvlPerRace[race] * 10 / perRace[race];
            float flvl = lvl / 10.0f;
            LOG_INFO("playerbots", "    {}: {}, avg lvl: {}", ChatHelper::FormatRace(race).c_str(), perRace[race],
                     flvl);
        }
    }

    LOG_INFO("playerbots", "Bots class:");
    for (uint8 cls = CLASS_WARRIOR; cls < MAX_CLASSES; ++cls)
    {
        if (perClass[cls])
        {
            uint32 lvl = lvlPerClass[cls] * 10 / perClass[cls];
            float flvl = lvl / 10.0f;
            LOG_INFO("playerbots", "    {}: {}, avg lvl: {}", ChatHelper::FormatClass(cls).c_str(), perClass[cls],
                     flvl);
        }
    }

    LOG_INFO("playerbots", "Bots role:");
    LOG_INFO("playerbots", "    tank: {}, heal: {}, dps: {}", tank, heal, dps);

    LOG_INFO("playerbots", "Bots status:");
    LOG_INFO("playerbots", "    Active: {}", active);
    LOG_INFO("playerbots", "    Moving: {}", moving);

    // LOG_INFO("playerbots", "Bots to:");
    // LOG_INFO("playerbots", "    update: {}", update);
    // LOG_INFO("playerbots", "    randomize: {}", randomize);
    // LOG_INFO("playerbots", "    teleport: {}", teleport);
    // LOG_INFO("playerbots", "    change_strategy: {}", changeStrategy);
    // LOG_INFO("playerbots", "    revive: {}", revive);

    LOG_INFO("playerbots", "    In flight: {}", inFlight);
    LOG_INFO("playerbots", "    On mount: {}", mounted);
    LOG_INFO("playerbots", "    In combat: {}", combat);
    LOG_INFO("playerbots", "    In BG: {}", inBg);
    LOG_INFO("playerbots", "    In Rest: {}", rest);
    LOG_INFO("playerbots", "    Dead: {}", dead);

    if (sPlayerbotAIConfig.EnableNewRpgStrategy)
    {
        LOG_INFO("playerbots", "Bots rpg status:");
        LOG_INFO("playerbots",
                 "    Idle: {}, Rest: {}, GoGrind: {}, GoCamp: {}, MoveRandom: {}, MoveNpc: {}, DoQuest: {}, "
                 "TravelFlight: {}, OutdoorPvP: {}, DoGather: {}, Travel: {}, Errands: {}",
                 rpgStatusCount[RPG_IDLE], rpgStatusCount[RPG_REST], rpgStatusCount[RPG_GO_GRIND],
                 rpgStatusCount[RPG_GO_CAMP], rpgStatusCount[RPG_WANDER_RANDOM], rpgStatusCount[RPG_WANDER_NPC],
                 rpgStatusCount[RPG_DO_QUEST], rpgStatusCount[RPG_TRAVEL_FLIGHT], rpgStatusCount[RPG_OUTDOOR_PVP],
                 rpgStatusCount[RPG_DO_GATHER], rpgStatusCount[RPG_TRAVEL], rpgStatusCount[RPG_ERRANDS]);

        PrintQuestTotals(rpgStasticTotal);
    }

    LOG_INFO("playerbots", "Bots engine:", dead);
    LOG_INFO("playerbots", "    Non-combat: {}, Combat: {}, Dead: {}", engine_noncombat, engine_combat, engine_dead);
}

NewRpgStatistic RandomPlayerbotMgr::CollectQuestStats()
{
    // Merge each bot's pending statistics on top of the last aggregation, so the report is fresh
    // even when PrintStats has not run yet.
    NewRpgStatistic total = rpgStasticTotal;
    for (PlayerBotMap::iterator i = playerBots.begin(); i != playerBots.end(); ++i)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(i->second);
        if (!botAI)
            continue;

        total += botAI->rpgStatistic;
    }
    return total;
}

void RandomPlayerbotMgr::PrintQuestTotals(NewRpgStatistic const& stats)
{
    LOG_INFO("playerbots", "Bots total quests:");
    LOG_INFO("playerbots", "    Accepted: {}, Completed: {}, Rewarded: {}, Dropped: {}, Abandoned: {}",
             stats.questAccepted, stats.questCompleted, stats.questRewarded, stats.questDropped,
             stats.questAbandoned);

    if (stats.questAccepted > 0)
    {
        LOG_INFO("playerbots", "    Completed: {:.2f}%, Rewarded: {:.2f}%, Dropped: {:.2f}%, Abandoned: {:.2f}%",
                 stats.questCompleted * 100.0f / stats.questAccepted,
                 stats.questRewarded * 100.0f / stats.questAccepted,
                 stats.questDropped * 100.0f / stats.questAccepted,
                 stats.questAbandoned * 100.0f / stats.questAccepted);
    }
}

void RandomPlayerbotMgr::PrintQuestStats()
{
    if (!sPlayerbotAIConfig.EnableNewRpgStrategy)
    {
        LOG_INFO("playerbots", "New RPG strategy is not enabled. Quest stats not available.");
        return;
    }

    LOG_INFO("playerbots", "=== QUEST STATISTICS REPORT ===");
    NewRpgStatistic const total = CollectQuestStats();
    PrintQuestTotals(total);
    LOG_INFO("playerbots", "");

    if (!sPlayerbotAIConfig.CollectDetailedQuestStats)
    {
        LOG_INFO("playerbots", "Detailed quest stats are disabled. Set Playerbots.CollectDetailedQuestStats = 1.");
        return;
    }

    constexpr size_t dropReasonCount = static_cast<size_t>(QuestDropReason::Count);
    constexpr size_t abandonReasonCount = static_cast<size_t>(QuestAbandonReason::Count);
    std::array<uint32, dropReasonCount> dropTotals{};
    std::array<uint32, abandonReasonCount> abandonTotals{};
    for (auto const& [questId, counters] : total.byQuest)
    {
        for (size_t i = 0; i < dropReasonCount; ++i)
            dropTotals[i] += counters.dropped[i];
        for (size_t i = 0; i < abandonReasonCount; ++i)
            abandonTotals[i] += counters.abandoned[i];
    }

    uint32 dropTotal = 0;
    for (uint32 count : dropTotals)
        dropTotal += count;
    if (dropTotal)
    {
        LOG_INFO("playerbots", "Quest drop reasons:");
        for (size_t i = 0; i < dropReasonCount; ++i)
            if (dropTotals[i])
                LOG_INFO("playerbots", "    {}: {}", QuestDropReasonName(static_cast<QuestDropReason>(i)),
                         dropTotals[i]);
        LOG_INFO("playerbots", "");
    }

    uint32 abandonTotal = 0;
    for (uint32 count : abandonTotals)
        abandonTotal += count;
    if (abandonTotal)
    {
        LOG_INFO("playerbots", "Quest abandon reasons:");
        for (size_t i = 0; i < abandonReasonCount; ++i)
            if (abandonTotals[i])
                LOG_INFO("playerbots", "    {}: {}", QuestAbandonReasonName(static_cast<QuestAbandonReason>(i)),
                         abandonTotals[i]);
        LOG_INFO("playerbots", "");
    }

    struct ProblemQuest
    {
        uint32 questId{0};
        uint32 problems{0};
        std::string reasons;
    };

    std::vector<ProblemQuest> problems;
    problems.reserve(total.byQuest.size());
    for (auto const& [questId, counters] : total.byQuest)
    {
        uint32 problemCount = 0;
        std::string reasons;
        for (size_t i = 0; i < dropReasonCount; ++i)
        {
            if (!counters.dropped[i])
                continue;
            problemCount += counters.dropped[i];
            if (!reasons.empty())
                reasons += ", ";
            reasons += std::string(QuestDropReasonName(static_cast<QuestDropReason>(i))) + " x" +
                       std::to_string(counters.dropped[i]);
        }
        for (size_t i = 0; i < abandonReasonCount; ++i)
        {
            if (!counters.abandoned[i])
                continue;
            problemCount += counters.abandoned[i];
            if (!reasons.empty())
                reasons += ", ";
            reasons += std::string(QuestAbandonReasonName(static_cast<QuestAbandonReason>(i))) + " x" +
                       std::to_string(counters.abandoned[i]);
        }

        if (problemCount)
            problems.push_back({questId, problemCount, std::move(reasons)});
    }

    if (!problems.empty())
    {
        std::sort(problems.begin(), problems.end(),
                  [](ProblemQuest const& a, ProblemQuest const& b) { return a.problems > b.problems; });

        LOG_INFO("playerbots", "Top quest problems (dropped + abandoned):");
        for (size_t i = 0; i < problems.size() && i < 10; ++i)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(problems[i].questId);
            LOG_INFO("playerbots", "    [{}] {} x{} ({})", problems[i].questId,
                     quest ? quest->GetTitle() : "Unknown Quest", problems[i].problems, problems[i].reasons);
        }
    }

    LOG_INFO("playerbots", "=== END QUEST STATISTICS REPORT ===");
}

void RandomPlayerbotMgr::ExportQuestStatsToJson()
{
    if (!sPlayerbotAIConfig.EnableNewRpgStrategy)
    {
        LOG_ERROR("playerbots", "New RPG strategy is not enabled. Quest stats not available.");
        return;
    }

    if (!sPlayerbotAIConfig.CollectDetailedQuestStats)
    {
        LOG_ERROR("playerbots", "Detailed quest stats are disabled. Set Playerbots.CollectDetailedQuestStats = 1.");
        return;
    }

    NewRpgStatistic const total = CollectQuestStats();

    auto dropName = [](size_t i) { return QuestDropReasonName(static_cast<QuestDropReason>(i)); };
    auto abandonName = [](size_t i) { return QuestAbandonReasonName(static_cast<QuestAbandonReason>(i)); };

    auto reasonsToJson = [](auto const& counts, auto nameFor)
    {
        std::ostringstream out;
        out << "{";
        bool first = true;
        for (size_t i = 0; i < counts.size(); ++i)
        {
            if (!counts[i])
                continue;
            if (!first)
                out << ", ";
            out << "\"" << JsonEscape(nameFor(i)) << "\": " << counts[i];
            first = false;
        }
        out << "}";
        return out.str();
    };

    struct QuestRow
    {
        uint32 questId{0};
        QuestCounters counters;
        uint32 Total() const
        {
            uint32 count = counters.accepted + counters.completed + counters.rewarded;
            for (uint32 value : counters.dropped)
                count += value;
            for (uint32 value : counters.abandoned)
                count += value;
            return count;
        }
    };

    std::vector<QuestRow> rows;
    rows.reserve(total.byQuest.size());
    for (auto const& [questId, counters] : total.byQuest)
        rows.push_back({questId, counters});

    std::sort(rows.begin(), rows.end(), [](QuestRow const& a, QuestRow const& b) { return a.Total() > b.Total(); });

    constexpr size_t dropReasonCount = static_cast<size_t>(QuestDropReason::Count);
    constexpr size_t abandonReasonCount = static_cast<size_t>(QuestAbandonReason::Count);
    std::array<uint32, dropReasonCount> dropTotals{};
    std::array<uint32, abandonReasonCount> abandonTotals{};
    for (QuestRow const& row : rows)
    {
        for (size_t i = 0; i < dropReasonCount; ++i)
            dropTotals[i] += row.counters.dropped[i];
        for (size_t i = 0; i < abandonReasonCount; ++i)
            abandonTotals[i] += row.counters.abandoned[i];
    }

    char stamp[32] = "";
    std::time_t const now = GetEpochTime().count();
    if (std::tm const* utc = std::gmtime(&now))
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", utc);

    std::ostringstream out;
    out << "{\n";
    out << "  \"generatedAt\": " << static_cast<uint64>(now) << ",\n";
    out << "  \"generatedAtUtc\": \"" << stamp << "\",\n";
    out << "  \"totals\": {\n";
    out << "    \"accepted\": " << total.questAccepted << ",\n";
    out << "    \"completed\": " << total.questCompleted << ",\n";
    out << "    \"rewarded\": " << total.questRewarded << ",\n";
    out << "    \"dropped\": " << total.questDropped << ",\n";
    out << "    \"abandoned\": " << total.questAbandoned << "\n";
    out << "  },\n";
    out << "  \"dropReasons\": " << reasonsToJson(dropTotals, dropName) << ",\n";
    out << "  \"abandonReasons\": " << reasonsToJson(abandonTotals, abandonName) << ",\n";
    out << "  \"quests\": [\n";

    for (size_t i = 0; i < rows.size(); ++i)
    {
        QuestRow const& row = rows[i];
        Quest const* quest = sObjectMgr->GetQuestTemplate(row.questId);
        uint32 dropped = 0;
        uint32 abandoned = 0;
        for (uint32 value : row.counters.dropped)
            dropped += value;
        for (uint32 value : row.counters.abandoned)
            abandoned += value;

        out << "    {\n";
        out << "      \"id\": " << row.questId << ",\n";
        out << "      \"name\": \"" << JsonEscape(quest ? quest->GetTitle() : "Unknown Quest") << "\",\n";
        out << "      \"accepted\": " << row.counters.accepted << ",\n";
        out << "      \"completed\": " << row.counters.completed << ",\n";
        out << "      \"rewarded\": " << row.counters.rewarded << ",\n";
        out << "      \"dropped\": " << dropped << ",\n";
        out << "      \"abandoned\": " << abandoned << ",\n";
        out << "      \"dropReasons\": " << reasonsToJson(row.counters.dropped, dropName) << ",\n";
        out << "      \"abandonReasons\": " << reasonsToJson(row.counters.abandoned, abandonName) << "\n";
        out << "    }" << (i + 1 < rows.size() ? "," : "") << "\n";
    }

    out << "  ]\n";
    out << "}\n";

    WriteJsonFile(LogsJsonPath("playerbots_quest_stats.json"), out.str(), "Quest stats");
}

double RandomPlayerbotMgr::GetBuyMultiplier(Player* bot)
{
    uint32 id = bot->GetGUID().GetCounter();
    uint32 value = GetEventValue(id, "buymultiplier");
    if (!value)
    {
        value = urand(50, 120);
        uint32 validIn = urand(sPlayerbotAIConfig.MinRandomBotsPriceChangeInterval,
                               sPlayerbotAIConfig.MaxRandomBotsPriceChangeInterval);
        SetEventValue(id, "buymultiplier", value, validIn);
    }

    return (double)value / 100.0;
}

double RandomPlayerbotMgr::GetSellMultiplier(Player* bot)
{
    uint32 id = bot->GetGUID().GetCounter();
    uint32 value = GetEventValue(id, "sellmultiplier");
    if (!value)
    {
        value = urand(80, 250);
        uint32 validIn = urand(sPlayerbotAIConfig.MinRandomBotsPriceChangeInterval,
                               sPlayerbotAIConfig.MaxRandomBotsPriceChangeInterval);
        SetEventValue(id, "sellmultiplier", value, validIn);
    }

    return (double)value / 100.0;
}

void RandomPlayerbotMgr::AddTradeDiscount(Player* bot, Player* master, int32 value)
{
    if (!master)
        return;

    uint32 discount = GetTradeDiscount(bot, master);
    int32 result = (int32)discount + value;
    discount = (result < 0 ? 0 : result);

    SetTradeDiscount(bot, master, discount);
}

void RandomPlayerbotMgr::SetTradeDiscount(Player* bot, Player* master, uint32 value)
{
    if (!master)
        return;

    uint32 botId = bot->GetGUID().GetCounter();
    uint32 masterId = master->GetGUID().GetCounter();

    std::ostringstream name;
    name << "trade_discount_" << masterId;
    SetEventValue(botId, name.str(), value, DAY);
}

uint32 RandomPlayerbotMgr::GetTradeDiscount(Player* bot, Player* master)
{
    if (!master)
        return 0;

    uint32 botId = bot->GetGUID().GetCounter();
    uint32 masterId = master->GetGUID().GetCounter();

    std::ostringstream name;
    name << "trade_discount_" << masterId;
    return GetEventValue(botId, name.str());
}

std::string const RandomPlayerbotMgr::HandleRemoteCommand(std::string const request)
{
    std::string::const_iterator pos = std::find(request.begin(), request.end(), ',');
    if (pos == request.end())
    {
        std::ostringstream out;
        out << "invalid request: " << request;
        return out.str();
    }

    std::string const command = std::string(request.begin(), pos);
    ObjectGuid guid = ObjectGuid::Create<HighGuid::Player>(atoi(std::string(pos + 1, request.end()).c_str()));
    Player* bot = GetPlayerBot(guid);
    if (!bot)
        return "invalid guid";

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return "invalid guid";

    return botAI->HandleRemoteCommand(command);
}

void RandomPlayerbotMgr::ChangeStrategy(Player* player)
{
    uint32 bot = player->GetGUID().GetCounter();

    if (frand(0.f, 100.f) > sPlayerbotAIConfig.RandomBotRpgChance)
    {
        LOG_INFO("playerbots", "Bot #{} <{}>: sent to grind spot", bot, player->GetName().c_str());
        ScheduleTeleport(bot, 30);
    }
    else
    {
        LOG_INFO("playerbots", "Changing strategy for bot #{} <{}> to RPG", bot, player->GetName().c_str());
        LOG_INFO("playerbots", "Bot #{} <{}>: sent to inn", bot, player->GetName().c_str());
        RandomTeleportForLevel(player);
        SetEventValue(bot, "teleport", 1, sPlayerbotAIConfig.MaxRandomBotTeleportInterval);
    }

    ScheduleChangeStrategy(bot);
}

void RandomPlayerbotMgr::ChangeStrategyOnce(Player* player)
{
    uint32 bot = player->GetGUID().GetCounter();

    if (frand(0.f, 100.f) > sPlayerbotAIConfig.RandomBotRpgChance)  // select grind / pvp
    {
        LOG_INFO("playerbots", "Bot #{} <{}>: sent to grind spot", bot, player->GetName().c_str());
        RandomTeleportForLevel(player);
        Refresh(player);
    }
    else
    {
        LOG_INFO("playerbots", "Bot #{} <{}>: sent to inn", bot, player->GetName().c_str());
        RandomTeleportForLevel(player);
    }
}

void RandomPlayerbotMgr::RandomTeleportForRpg(Player* bot)
{
    uint32 race = bot->getRace();
    uint32 level = bot->GetLevel();
    LOG_DEBUG("playerbots", "Random teleporting bot {} for RPG ({} locations available)", bot->GetName().c_str(),
              rpgLocsCacheLevel[race].size());
    EventLog::SourceScope rpgScope("mgr_rpg");
    RandomTeleport(bot, rpgLocsCacheLevel[race][level], true);
}

void RandomPlayerbotMgr::Remove(Player* bot)
{
    ObjectGuid owner = bot->GetGUID();

    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_OWNER);
    stmt->SetData(0, 0);
    stmt->SetData(1, owner.GetCounter());
    PlayerbotsDatabase.Execute(stmt);

    uint32 botId = owner.GetCounter();
    {
        std::lock_guard<std::mutex> guard(_eventCacheLock);
        eventCache.erase(botId);
    }

    // Called from HireAction on a map thread: the logout runs on the world thread
    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<BotLogoutOperation>(owner));
}

CreatureData const* RandomPlayerbotMgr::GetCreatureDataByEntry(uint32 entry)
{
    if (entry != 0)
    {
        for (auto const& itr : sObjectMgr->GetAllCreatureData())
            if (itr.second.id == entry)
                return &itr.second;
    }

    return nullptr;
}

ObjectGuid RandomPlayerbotMgr::GetBattleMasterGUID(Player* bot, BattlegroundTypeId bgTypeId)
{
    ObjectGuid battleMasterGUID = ObjectGuid::Empty;

    TeamId team = bot->GetTeamId();
    std::vector<uint32> Bms;

    // find, not operator[]: several map threads read the cache at once
    for (TeamId const side : {team, TEAM_NEUTRAL})
    {
        auto const byType = BattleMastersCache.find(side);
        if (byType == BattleMastersCache.end())
            continue;

        auto const entries = byType->second.find(bgTypeId);
        if (entries != byType->second.end())
            Bms.insert(Bms.end(), entries->second.begin(), entries->second.end());
    }

    if (Bms.empty())
        return battleMasterGUID;

    float dist1 = FLT_MAX;

    for (auto i = begin(Bms); i != end(Bms); ++i)
    {
        CreatureData const* data = nullptr;
        auto spawnIt = BattleMasterSpawnIds.find(*i);
        if (spawnIt == BattleMasterSpawnIds.end())
            data = sRandomPlayerbotMgr.GetCreatureDataByEntry(*i);
        else if (spawnIt->second)
            data = sObjectMgr->GetCreatureData(spawnIt->second);

        // Before GetUnit, which reads the spawn's map: another map can be updating on its own thread
        if (!data || data->mapid != bot->GetMapId())
            continue;

        Unit* Bm = PlayerbotAI::GetUnit(data);
        if (!Bm)
            continue;

        // return first available guid on map if queue from anywhere
        if (!BattlegroundMgr::IsArenaType(bgTypeId))
        {
            battleMasterGUID = Bm->GetGUID();
            break;
        }

        AreaTableEntry const* zone = sAreaTableStore.LookupEntry(Bm->GetZoneId());
        if (!zone)
            continue;

        if (zone->team == 4 && bot->GetTeamId() == TEAM_ALLIANCE)
            continue;

        if (zone->team == 2 && bot->GetTeamId() == TEAM_HORDE)
            continue;

        if (Bm->getDeathState() == DeathState::Dead)
            continue;

        float dist2 = ServerFacade::instance().GetDistance2d(bot, data->posX, data->posY);
        if (dist2 < dist1)
        {
            dist1 = dist2;
            battleMasterGUID = Bm->GetGUID();
        }
    }

    return battleMasterGUID;
}

namespace
{
// Playerbots.ArenaOnly.SpreadContinents: three safe spots per continent and faction (the faction's cities and towns or
// neutral ones, positions from game_tele): [continent][0 alliance, 1 horde][spot]
struct ArenaOnlySpot
{
    uint32 MapId;
    float X;
    float Y;
    float Z;
    float O;
};

constexpr uint32 ArenaOnlyContinentMaps[4] = {0, 1, 530, 571};
constexpr ArenaOnlySpot ArenaOnlySpots[4][2][3] = {
    // Eastern Kingdoms: Stormwind, Ironforge, Booty Bay / Undercity, Grom'gol, Booty Bay
    {{{0, -8833.38f, 628.63f, 94.01f, 1.065f},
      {0, -4918.88f, -940.41f, 501.56f, 5.423f},
      {0, -14297.2f, 530.99f, 8.78f, 3.989f}},
     {{0, 1584.14f, 240.31f, -52.15f, 0.042f},
      {0, -12388.9f, 172.58f, 2.83f, 1.918f},
      {0, -14297.2f, 530.99f, 8.78f, 3.989f}}},
    // Kalimdor: Darnassus, Gadgetzan, Everlook / Orgrimmar, Thunder Bluff, Ratchet
    {{{1, 9949.56f, 2284.21f, 1341.4f, 1.596f},
      {1, -7177.15f, -3785.34f, 8.37f, 6.102f},
      {1, 6725.69f, -4619.44f, 720.91f, 4.668f}},
     {{1, 1629.85f, -4373.64f, 31.56f, 3.698f},
      {1, -1277.37f, 124.8f, 131.29f, 5.223f},
      {1, -956.66f, -3754.71f, 5.33f, 0.997f}}},
    // Outland: Shattrath, Area 52, Honor Hold / Shattrath, Area 52, Thrallmar
    {{{530, -1838.16f, 5301.79f, -12.43f, 5.952f},
      {530, 3043.33f, 3681.33f, 143.07f, 5.075f},
      {530, -748.21f, 2681.52f, 100.35f, 5.748f}},
     {{530, -1838.16f, 5301.79f, -12.43f, 5.952f},
      {530, 3043.33f, 3681.33f, 143.07f, 5.075f},
      {530, 156.25f, 2673.45f, 85.16f, 0.382f}}},
    // Northrend: Dalaran, Valiance Keep, Valgarde / Dalaran, Warsong Hold, Vengeance Landing
    {{{571, 5807.98f, 588.49f, 660.94f, 1.666f},
      {571, 2213.95f, 5273.15f, 11.26f, 5.893f},
      {571, 564.4f, -4944.94f, 18.6f, 5.365f}},
     {{571, 5807.98f, 588.49f, 660.94f, 1.666f},
      {571, 2741.29f, 6097.16f, 76.91f, 0.732f},
      {571, 1942.86f, -6167.11f, 23.72f, 2.643f}}},
};
}  // namespace

uint32 RandomPlayerbotMgr::ArenaOnlyHomeKey(Player* bot)
{
    for (uint8 slot = ARENA_SLOT_2v2; slot <= ARENA_SLOT_5v5; ++slot)
    {
        if (uint32 const teamId = bot->GetArenaTeamId(slot))
            return teamId;
    }

    return bot->GetGUID().GetCounter();
}

WorldLocation RandomPlayerbotMgr::ArenaOnlyHomeSpot(uint32 key, bool horde)
{
    ArenaOnlySpot const& spot = ArenaOnlySpots[ArenaOnlyContinent(key)][horde ? 1 : 0][(key / 4) % 3];
    return WorldLocation(spot.MapId, spot.X, spot.Y, spot.Z, spot.O);
}

bool RandomPlayerbotMgr::PlaceArenaOnlyHome(Player* bot)
{
    if (bot->InBattleground() || bot->InBattlegroundQueue() || bot->IsBeingTeleported() || bot->IsInFlight() ||
        !bot->IsAlive() || bot->IsInCombat())
        return false;

    // Wintergrasp's war is a match, too, from the moment its raid takes the bot in
    if (Group const* const group = bot->GetGroup(); group && group->isBFGroup())
        return false;

    WorldLocation const home = ArenaOnlyHomeSpot(ArenaOnlyHomeKey(bot), bot->GetTeamId() == TEAM_HORDE);
    if (bot->GetMapId() == home.GetMapId())
        return false;

    LOG_DEBUG("playerbots", "Bot {} <{}>: arena only, waits on map {}", bot->GetGUID().GetCounter(), bot->GetName(),
              home.GetMapId());
    bot->TeleportTo(home);
    EventLog::Honesty(bot, EventLog::HonestyKind::Teleport, "mgr_arena_wait", home.GetMapId());
    return true;
}

int32 RandomPlayerbotMgr::RatedArenaBracket(uint32 cap)
{
    // The arena maps share their brackets; Nagrand Arena's stands for all (as in SameArenaBracket)
    constexpr uint32 NagrandArenaMap = 559;
    PvPDifficultyEntry const* bracket = GetBattlegroundBracketByLevel(NagrandArenaMap, cap);
    return bracket ? static_cast<int32>(bracket->GetBracketId()) : -1;
}

uint32 RandomPlayerbotMgr::RatedArenaQueueOpening(uint32 slots, uint32 count, uint32 running, bool uncapped)
{
    // A count of 0 keeps the arena type off; uncapped, any count only turns it on
    if (!count)
        return 0;

    if (uncapped)
        return 1;

    return running >= count ? 0 : std::min(slots, count - running);
}

bool RandomPlayerbotMgr::RatedArenaCaptainMayQueue(uint32 queuedPlayers, uint32 bracketSize, uint32 opening,
                                                   uint32 running, bool uncapped)
{
    if (uncapped)
        return opening != 0;

    return queuedPlayers < bracketSize * (opening + running);
}

namespace
{
// Playerbots.ArenaOnly.Enable: idle cycles (back from a battleground -> next queue) and rated joins since the start
constexpr uint32 ArenaOnlyIdleBucketSeconds[5] = {5, 10, 20, 40, 80};
std::atomic<uint64> arenaOnlyIdleCycles{0};
std::atomic<uint64> arenaOnlyIdleMsTotal{0};
std::atomic<uint32> arenaOnlyIdleMsMax{0};
std::array<std::atomic<uint64>, 6> arenaOnlyIdleBuckets{};
std::atomic<uint64> arenaOnlyJoinsSent{0};
std::atomic<uint64> arenaOnlyJoinsNotReady{0};
std::atomic<uint64> arenaOnlyInvitesAccepted{0};
std::atomic<uint64> arenaOnlyHonorKills{0};
std::atomic<uint64> arenaOnlyNoBattlemaster{0};
// Captains of a standing arena group (any server): joins held back for a busy member, and the waits they made (first
// held join -> the group queues), keyed by captain
std::atomic<uint64> arenaPartnerBusy{0};
std::atomic<uint64> arenaPartnerWaits{0};
std::atomic<uint64> arenaPartnerWaitMsTotal{0};
std::atomic<uint32> arenaPartnerWaitMsMax{0};
std::array<std::atomic<uint64>, 6> arenaPartnerWaitBuckets{};
std::atomic<uint32> arenaPartnerBusyLogged{0};
// Releases dropped as stale: the captain's last held join lies more than ArenaPartnerHoldGapMs back (its group
// dissolved or re-formed through the non-standing path meanwhile), so the time since its first hold is no wait
std::atomic<uint64> arenaPartnerStale{0};
// A held captain retries every bg join check (about 2 s); a longer gap between two holds means a new hold
constexpr uint32 ArenaPartnerHoldGapMs = 60 * IN_MILLISECONDS;
struct ArenaPartnerHold
{
    uint32 first;
    uint32 last;
};
std::mutex arenaPartnerBusyLock;
std::unordered_map<ObjectGuid::LowType, ArenaPartnerHold> arenaPartnerBusySince;
// .playerbots arenaonly force join (console, world thread only): the captain, its partner given a battleground id of
// no battleground, and the held-join count before
ObjectGuid arenaOnlyForcedCaptain;
ObjectGuid arenaOnlyForcedPartner;
uint64 arenaOnlyForcedBusyBefore = 0;
// .playerbots arenaonly force bg (console, world thread only): the bot given a battleground id of no battleground,
// and its strategy lists before
constexpr uint32 ArenaOnlyForcedBattlegroundId = 0xFFFFFFF0;
ObjectGuid arenaOnlyForcedBot;
std::vector<std::string> arenaOnlyForcedCombat;
std::vector<std::string> arenaOnlyForcedNonCombat;
}  // namespace

void RandomPlayerbotMgr::NoteArenaOnlyIdle(uint32 ms)
{
    ++arenaOnlyIdleCycles;
    arenaOnlyIdleMsTotal += ms;
    uint32 max = arenaOnlyIdleMsMax.load();
    while (ms > max && !arenaOnlyIdleMsMax.compare_exchange_weak(max, ms))
        max = arenaOnlyIdleMsMax.load();

    size_t bucket = 0;
    while (bucket < 5 && ms >= ArenaOnlyIdleBucketSeconds[bucket] * IN_MILLISECONDS)
        ++bucket;

    ++arenaOnlyIdleBuckets[bucket];
}

void RandomPlayerbotMgr::NoteArenaOnlyJoin(bool sent) { ++(sent ? arenaOnlyJoinsSent : arenaOnlyJoinsNotReady); }

void RandomPlayerbotMgr::NoteArenaOnlyInviteAccepted() { ++arenaOnlyInvitesAccepted; }

void RandomPlayerbotMgr::NoteArenaOnlyNoBattlemaster() { ++arenaOnlyNoBattlemaster; }

void RandomPlayerbotMgr::NoteArenaGroupReady(Player* captain, Player* busyMember)
{
    uint32 const now = getMSTime();
    ObjectGuid::LowType const key = captain->GetGUID().GetCounter();
    if (busyMember)
    {
        ++arenaPartnerBusy;
        bool first = false;
        {
            std::lock_guard<std::mutex> guard(arenaPartnerBusyLock);
            auto const [it, added] = arenaPartnerBusySince.try_emplace(key, ArenaPartnerHold{now, now});
            first = added;
            if (!added)
            {
                // an old entry of a hold that ended without the group queueing: this is a new hold
                if (getMSTimeDiff(it->second.last, now) > ArenaPartnerHoldGapMs)
                {
                    it->second.first = now;
                    first = true;
                }

                it->second.last = now;
            }
        }

        // the member may stand on another map: only plain fields are read
        if (!first || !sPlayerbotAIConfig.ArenaOnly.Enable || arenaPartnerBusyLogged.fetch_add(1) >= 200)
            return;

        LOG_INFO(
            "playerbots",
            "ARENA partner busy: captain {} holds its join for {}: map {} instance {}, battleground id {} type {}, "
            "queued {}, free queue slot {}, alive {}, teleporting {}, in world {} (first 200 of a start)",
            captain->GetName(), busyMember->GetName(), busyMember->GetMapId(), busyMember->GetInstanceId(),
            busyMember->GetBattlegroundId(), uint32(busyMember->GetBattlegroundTypeId()),
            busyMember->InBattlegroundQueue(), busyMember->HasFreeBattlegroundQueueId(), busyMember->IsAlive(),
            busyMember->IsBeingTeleported(), busyMember->IsInWorld());
        return;
    }

    uint32 since = 0;
    {
        std::lock_guard<std::mutex> guard(arenaPartnerBusyLock);
        auto const it = arenaPartnerBusySince.find(key);
        if (it == arenaPartnerBusySince.end())
            return;

        ArenaPartnerHold const hold = it->second;
        arenaPartnerBusySince.erase(it);
        if (getMSTimeDiff(hold.last, now) > ArenaPartnerHoldGapMs)
        {
            ++arenaPartnerStale;
            return;
        }

        since = hold.first;
    }

    uint32 const ms = getMSTimeDiff(since, now);
    ++arenaPartnerWaits;
    arenaPartnerWaitMsTotal += ms;
    uint32 max = arenaPartnerWaitMsMax.load();
    while (ms > max && !arenaPartnerWaitMsMax.compare_exchange_weak(max, ms))
        max = arenaPartnerWaitMsMax.load();

    size_t bucket = 0;
    while (bucket < 5 && ms >= ArenaOnlyIdleBucketSeconds[bucket] * IN_MILLISECONDS)
        ++bucket;

    ++arenaPartnerWaitBuckets[bucket];
}

bool RandomPlayerbotMgr::ArenaOnlyOnMatchMap(Player* bot)
{
    // A forced open-world fight of the test harness is a match, too: its fighters need their combat strategies
    PvpTestFightTable const& fights = PvpTestFightStats::Instance().Table();
    if (fights.Running() && fights.Has(bot->GetGUID().GetRawValue()))
        return true;

    if (!bot->IsInWorld())
        return false;

    if (!bot->InBattleground())
        return SidePlans::InMatch(bot);  // Wintergrasp's war

    // A battleground's map has the battleground's instance id (MapInstanced::CreateBattleground)
    Map* map = bot->FindMap();
    return map && map->IsBattlegroundOrArena() && map->GetInstanceId() == bot->GetBattlegroundId();
}

void RandomPlayerbotMgr::NoteArenaOnlyHonorKill(Player* player, Player* victim, float& honor)
{
    // Map thread: an atomic and one log line per kill (rare); the state shows which path paid the honor
    ++arenaOnlyHonorKills;
    Battleground* bg = player->GetBattleground(true);
    Map* map = player->FindMap();
    Map* victimMap = victim->FindMap();
    LOG_INFO("playerbots",
             "ARENAONLY honor kill: bot {} <{}> victim {} <{}>, honor {} taken back; bot map {} instance {} "
             "(battleground map {}), zone {}, area {}, battleground id {} type {} (found {}, its type {}, status {}, "
             "its map {}), in arena {}, on match map {}, teleporting {}, dead {}, pet {}; victim map {} instance {}, "
             "battleground id {}, in arena {}",
             player->GetGUID().GetCounter(), player->GetName(), victim->GetGUID().GetCounter(), victim->GetName(),
             static_cast<uint32>(honor), player->GetMapId(), map ? map->GetInstanceId() : 0,
             map && map->IsBattlegroundOrArena(), player->GetZoneId(), player->GetAreaId(), player->GetBattlegroundId(),
             static_cast<uint32>(player->GetBattlegroundTypeId()), bg != nullptr,
             bg ? static_cast<uint32>(bg->GetBgTypeID()) : 0, bg ? static_cast<uint32>(bg->GetStatus()) : 0,
             bg && bg->FindBgMap(), player->InArena(), ArenaOnlyOnMatchMap(player), player->IsBeingTeleported(),
             player->isDead(), player->GetPet() != nullptr, victim->GetMapId(),
             victimMap ? victimMap->GetInstanceId() : 0, victim->GetBattlegroundId(), victim->InArena());

    // The hook runs after the kill counts went up and before the honor is added
    honor = 0.0f;
    player->ApplyModUInt32Value(PLAYER_FIELD_KILLS, 1, false);
    player->ApplyModUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS, 1, false);
}

bool RandomPlayerbotMgr::HandleArenaOnlyForceCommand(ChatHandler* handler, char const* args)
{
    // Console, world thread (the map threads are idle), M17d-b's forced checks on live bots. "honor": a waiting
    // Alliance bot is credited a kill of a waiting Horde bot of its level through the core's honor path; its honor and
    // kill counts must stay and the counter rise. "bg": the first call gives a waiting bot a battleground id of no
    // battleground (an accepted invite without the port), the second (a few seconds later) checks that its updates
    // kept the waiting strategies and clears the id. Lab diagnostics: refused unless Playerbots.ArenaOnly.Enable is on
    if (!sPlayerbotAIConfig.ArenaOnly.Enable)
    {
        handler->PSendSysMessage("ARENAONLY force: refused, Playerbots.ArenaOnly.Enable is off");
        return true;
    }

    auto const waiting = [](Player* bot)
    {
        return bot && bot->IsInWorld() && bot->IsAlive() && !bot->IsBeingTeleported() && !bot->InBattleground() &&
               !bot->InBattlegroundQueue() && GET_PLAYERBOT_AI(bot);
    };

    std::string const mode = args ? args : "";
    if (mode == "honor")
    {
        Player* killer = nullptr;
        Player* victim = nullptr;
        for (auto const& [guid, bot] : sRandomPlayerbotMgr.playerBots)
        {
            if (waiting(bot) && !bot->HasNoPVPCreditAura() && bot->GetTeamId() == TEAM_ALLIANCE)
            {
                killer = bot;
                break;
            }
        }

        for (auto const& [guid, bot] : sRandomPlayerbotMgr.playerBots)
        {
            if (killer && waiting(bot) && !bot->HasNoPVPCreditAura() && bot->GetTeamId() == TEAM_HORDE &&
                bot->GetLevel() == killer->GetLevel())
            {
                victim = bot;
                break;
            }
        }

        if (!killer || !victim)
        {
            handler->PSendSysMessage("ARENAONLY force honor: no waiting Alliance and Horde bots of one level found");
            return true;
        }

        uint32 const honorBefore = killer->GetHonorPoints();
        uint32 const lifetimeBefore = killer->GetUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS);
        uint32 const todayBefore = killer->GetUInt32Value(PLAYER_FIELD_KILLS);
        uint64 const countBefore = arenaOnlyHonorKills.load();
        killer->RewardHonor(victim, 1);
        uint32 const honorAfter = killer->GetHonorPoints();
        uint32 const lifetimeAfter = killer->GetUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS);
        uint32 const todayAfter = killer->GetUInt32Value(PLAYER_FIELD_KILLS);
        bool const pass = honorAfter == honorBefore && lifetimeAfter == lifetimeBefore && todayAfter == todayBefore &&
                          arenaOnlyHonorKills.load() == countBefore + 1;
        handler->PSendSysMessage(
            "ARENAONLY force honor: {} - bot {} credited a kill of {}: honor {} -> {}, lifetime kills {} -> {}, "
            "today {} -> {}, counted {}",
            pass ? "PASS" : "FAIL", killer->GetName(), victim->GetName(), honorBefore, honorAfter, lifetimeBefore,
            lifetimeAfter, todayBefore, todayAfter, arenaOnlyHonorKills.load() - countBefore);
        return true;
    }

    if (mode == "bg" && arenaOnlyForcedBot.IsEmpty())
    {
        for (auto const& [guid, bot] : sRandomPlayerbotMgr.playerBots)
        {
            if (!waiting(bot))
                continue;

            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            arenaOnlyForcedCombat = botAI->GetStrategies(BOT_STATE_COMBAT);
            arenaOnlyForcedNonCombat = botAI->GetStrategies(BOT_STATE_NON_COMBAT);
            bot->SetBattlegroundId(ArenaOnlyForcedBattlegroundId, BATTLEGROUND_NA, PLAYER_MAX_BATTLEGROUND_QUEUES,
                                   false, false, bot->GetTeamId());
            arenaOnlyForcedBot = bot->GetGUID();
            handler->PSendSysMessage(
                "ARENAONLY force bg: bot {} on map {} has battleground id {} (no such battleground), strategies {} "
                "combat, {} non-combat; run \"force bg\" again in a few seconds",
                bot->GetName(), bot->GetMapId(), ArenaOnlyForcedBattlegroundId, arenaOnlyForcedCombat.size(),
                arenaOnlyForcedNonCombat.size());
            return true;
        }

        handler->PSendSysMessage("ARENAONLY force bg: no waiting random bot found");
        return true;
    }

    if (mode == "bg")
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(arenaOnlyForcedBot);
        arenaOnlyForcedBot.Clear();
        PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI)
        {
            handler->PSendSysMessage("ARENAONLY force bg: the forced bot is gone");
            return true;
        }

        bool const idKept = bot->GetBattlegroundId() == ArenaOnlyForcedBattlegroundId;
        bool const onMatchMap = ArenaOnlyOnMatchMap(bot);
        bool const strategiesKept = botAI->GetStrategies(BOT_STATE_COMBAT) == arenaOnlyForcedCombat &&
                                    botAI->GetStrategies(BOT_STATE_NON_COMBAT) == arenaOnlyForcedNonCombat;
        if (idKept)
            bot->SetBattlegroundId(0, BATTLEGROUND_TYPE_NONE, PLAYER_MAX_BATTLEGROUND_QUEUES, false, false,
                                   TEAM_NEUTRAL);

        handler->PSendSysMessage(
            "ARENAONLY force bg: {} - bot {}: id kept {}, on match map {}, waiting strategies kept {}; id cleared",
            idKept && !onMatchMap && strategiesKept ? "PASS" : "FAIL", bot->GetName(), idKept, onMatchMap,
            strategiesKept);
        return true;
    }

    // "join": the first call gives the partner of a waiting captain with a standing group a battleground id of no
    // battleground (a member still in its last match); the second (a few seconds later) checks that the captain held
    // its join (count up, not queued) and clears the id
    if (mode == "join" && arenaOnlyForcedCaptain.IsEmpty())
    {
        for (auto const& [guid, bot] : sRandomPlayerbotMgr.playerBots)
        {
            if (!waiting(bot) || !bot->GetGroup() || bot->GetGroup()->GetLeaderGUID() != bot->GetGUID())
                continue;

            for (ArenaType const type : {ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5})
            {
                ArenaTeam* team = sArenaTeamMgr->GetArenaTeamByCaptain(bot->GetGUID(), type);
                if (!team || !LeadsCompleteArenaTeamGroup(bot, team, type))
                    continue;

                Player* partner = nullptr;
                for (Group::MemberSlot const& slot : bot->GetGroup()->GetMemberSlots())
                {
                    Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
                    if (member && member != bot && waiting(member))
                        partner = member;
                }

                if (!partner)
                    continue;

                partner->SetBattlegroundId(ArenaOnlyForcedBattlegroundId, BATTLEGROUND_NA,
                                           PLAYER_MAX_BATTLEGROUND_QUEUES, false, false, partner->GetTeamId());
                arenaOnlyForcedCaptain = bot->GetGUID();
                arenaOnlyForcedPartner = partner->GetGUID();
                arenaOnlyForcedBusyBefore = arenaPartnerBusy.load();
                handler->PSendSysMessage(
                    "ARENAONLY force join: captain {} of team #{} ({}v{}), partner {} has battleground id {} (no such "
                    "battleground); run \"force join\" again in a few seconds",
                    bot->GetName(), team->GetId(), uint32(type), uint32(type), partner->GetName(),
                    ArenaOnlyForcedBattlegroundId);
                return true;
            }
        }

        handler->PSendSysMessage(
            "ARENAONLY force join: no waiting captain with a standing group and a waiting partner found; try again");
        return true;
    }

    if (mode == "join")
    {
        Player* captain = ObjectAccessor::FindConnectedPlayer(arenaOnlyForcedCaptain);
        Player* partner = ObjectAccessor::FindConnectedPlayer(arenaOnlyForcedPartner);
        arenaOnlyForcedCaptain.Clear();
        arenaOnlyForcedPartner.Clear();
        bool const idKept = partner && partner->GetBattlegroundId() == ArenaOnlyForcedBattlegroundId;
        if (idKept)
            partner->SetBattlegroundId(0, BATTLEGROUND_TYPE_NONE, PLAYER_MAX_BATTLEGROUND_QUEUES, false, false,
                                       TEAM_NEUTRAL);

        if (!captain || !partner)
        {
            handler->PSendSysMessage("ARENAONLY force join: the captain or the partner is gone");
            return true;
        }

        uint64 const held = arenaPartnerBusy.load() - arenaOnlyForcedBusyBefore;
        bool const captainQueued = captain->InBattlegroundQueue();
        handler->PSendSysMessage(
            "ARENAONLY force join: {} - captain {}: joins held {} (all captains), captain queued {}, partner id kept "
            "{}; id cleared",
            held && !captainQueued && idKept ? "PASS" : "FAIL", captain->GetName(), held, captainQueued, idKept);
        return true;
    }

    handler->PSendSysMessage("ARENAONLY force: use \"force honor\", \"force bg\" (twice) or \"force join\" (twice)");
    return true;
}

bool RandomPlayerbotMgr::HandleArenaOnlyStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    // Console, world thread: one pass over the random bots
    uint32 bots = 0;
    uint32 inArena = 0;
    uint32 inBattleground = 0;
    uint32 queued = 0;
    uint32 idle = 0;
    uint32 teleporting = 0;
    std::array<uint32, 5> waitingByMap{};  // maps 0, 1, 530, 571, other: queued and idle bots
    for (auto const& [guid, bot] : sRandomPlayerbotMgr.playerBots)
    {
        if (!bot)
            continue;

        ++bots;
        if (!bot->IsInWorld() || bot->IsBeingTeleported())
        {
            ++teleporting;
            continue;
        }

        if (bot->InBattleground())
        {
            ++(bot->InArena() ? inArena : inBattleground);
            continue;
        }

        ++(bot->InBattlegroundQueue() ? queued : idle);
        size_t index = 4;
        for (size_t i = 0; i < 4; ++i)
        {
            if (bot->GetMapId() == ArenaOnlyContinentMaps[i])
                index = i;
        }

        ++waitingByMap[index];
    }

    handler->PSendSysMessage("ARENAONLY: enable {}, spread {}, uncapped queue {}", sPlayerbotAIConfig.ArenaOnly.Enable,
                             sPlayerbotAIConfig.ArenaOnly.SpreadContinents,
                             sPlayerbotAIConfig.Lone.RatedQueueUncapped);
    handler->PSendSysMessage(
        "ARENAONLY: bots {}: in arena {}, in battleground {}, queued {}, idle {}, teleporting {}; waiting by map: "
        "0 {}, 1 {}, 530 {}, 571 {}, other {}",
        bots, inArena, inBattleground, queued, idle, teleporting, waitingByMap[0], waitingByMap[1], waitingByMap[2],
        waitingByMap[3], waitingByMap[4]);
    uint64 const cycles = arenaOnlyIdleCycles.load();
    handler->PSendSysMessage(
        "ARENAONLY: idle cycles {}, mean {} ms, max {} ms, under 5/10/20/40/80 s and over {}/{}/{}/{}/{}/{}; rated "
        "joins sent {}, team not ready {}, invites accepted at once {}",
        cycles, cycles ? arenaOnlyIdleMsTotal.load() / cycles : 0, arenaOnlyIdleMsMax.load(),
        arenaOnlyIdleBuckets[0].load(), arenaOnlyIdleBuckets[1].load(), arenaOnlyIdleBuckets[2].load(),
        arenaOnlyIdleBuckets[3].load(), arenaOnlyIdleBuckets[4].load(), arenaOnlyIdleBuckets[5].load(),
        arenaOnlyJoinsSent.load(), arenaOnlyJoinsNotReady.load(), arenaOnlyInvitesAccepted.load());
    handler->PSendSysMessage(
        "ARENAONLY: honorable kills outside an arena {} (gain taken back; one \"ARENAONLY honor kill\" log line each)",
        arenaOnlyHonorKills.load());
    uint64 const waits = arenaPartnerWaits.load();
    handler->PSendSysMessage(
        "ARENAONLY: joins held for a busy partner {} (the core would drop them), waits {}, mean {} ms, max {} ms, "
        "under 5/10/20/40/80 s and over {}/{}/{}/{}/{}/{}, stale holds dropped {}; arena joins without a battlemaster "
        "on the map {}",
        arenaPartnerBusy.load(), waits, waits ? arenaPartnerWaitMsTotal.load() / waits : 0,
        arenaPartnerWaitMsMax.load(), arenaPartnerWaitBuckets[0].load(), arenaPartnerWaitBuckets[1].load(),
        arenaPartnerWaitBuckets[2].load(), arenaPartnerWaitBuckets[3].load(), arenaPartnerWaitBuckets[4].load(),
        arenaPartnerWaitBuckets[5].load(), arenaPartnerStale.load(), arenaOnlyNoBattlemaster.load());
    return true;
}

bool RandomPlayerbotMgr::HandleArenaOnlySelftestCommand(ChatHandler* handler, char const* /*args*/)
{
    uint32 checks = 0;
    uint32 failures = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            handler->PSendSysMessage("ARENAONLY selftest FAIL: {}", what);
        }
    };

    // The continents: 4000 team ids split evenly, each continent's teams evenly over its three spots, every spot on
    // its continent's map
    std::array<uint32, 4> perContinent{};
    std::array<std::array<uint32, 3>, 4> perSpot{};
    bool mapsRight = true;
    for (uint32 key = 1; key <= 4000; ++key)
    {
        uint32 const continent = ArenaOnlyContinent(key);
        ++perContinent[continent];
        ++perSpot[continent][(key / 4) % 3];
        for (bool horde : {false, true})
            mapsRight = mapsRight && ArenaOnlyHomeSpot(key, horde).GetMapId() == ArenaOnlyContinentMaps[continent];
    }

    check(perContinent[0] == 1000 && perContinent[1] == 1000 && perContinent[2] == 1000 && perContinent[3] == 1000,
          Acore::StringFormat("4000 teams: {} / {} / {} / {} per continent", perContinent[0], perContinent[1],
                              perContinent[2], perContinent[3]));
    bool spotsEven = true;
    for (auto const& spots : perSpot)
    {
        auto const [low, high] = std::minmax_element(spots.begin(), spots.end());
        spotsEven = spotsEven && *high - *low <= 1;
    }

    check(spotsEven, "each continent's teams spread over its three spots within 1");
    check(mapsRight, "every spot lies on its continent's map");

    // The queue rule: capped as before, uncapped every free team
    check(RatedArenaQueueOpening(1, 250, 10, false) == 1 && RatedArenaQueueOpening(250, 250, 10, false) == 240 &&
              RatedArenaQueueOpening(250, 250, 250, false) == 0 && RatedArenaQueueOpening(250, 0, 0, false) == 0,
          "capped: the opening is min(slots, count - running), 0 at the count");
    check(RatedArenaQueueOpening(1, 2, 500, true) == 1 && RatedArenaQueueOpening(1, 0, 0, true) == 0,
          "uncapped: open whenever the count is above 0, closed at 0");
    check(!RatedArenaCaptainMayQueue(8, 4, 1, 1, false) && RatedArenaCaptainMayQueue(4, 4, 1, 1, false),
          "capped: a captain queues while fewer than bracket x (opening + running) are queued");
    check(RatedArenaCaptainMayQueue(100000, 4, 1, 0, true) && !RatedArenaCaptainMayQueue(0, 4, 0, 0, true),
          "uncapped: every captain queues while the queue is open");

    // The rating seed: 1500 at the median, linear in the percentile, clamped
    check(RandomPlayerbotFactory::SeedRating(0.5, 800.0, 0.0) == 1500 &&
              RandomPlayerbotFactory::SeedRating(0.0, 800.0, 0.0) == 1100 &&
              RandomPlayerbotFactory::SeedRating(1.0, 800.0, 0.0) == 1900 &&
              RandomPlayerbotFactory::SeedRating(0.5, 800.0, 37.4) == 1537,
          "seed: 1500 + spread x (p - 0.5) + noise");
    check(RandomPlayerbotFactory::SeedRating(0.0, 800.0, -5000.0) == 0 &&
              RandomPlayerbotFactory::SeedRating(1.0, 3000.0, 5000.0) == 4000,
          "seed: clamped to 0-4000");
    handler->PSendSysMessage("ARENAONLY selftest: {} checks, {} failed", checks, failures);
    return failures == 0;
}
