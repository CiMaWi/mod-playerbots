/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTEST_H
#define _PLAYERBOT_PVPTEST_H

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"
#include "PvpTestArenaJob.h"
#include "PvpTestFight.h"
#include "PvpTestPlan.h"
#include "PvpTestRecord.h"
#include "PvpTestUtil.h"

class ChatHandler;
class Player;

// Opt-in PvP harness (Playerbots.PvpTest.Enable): GM and console commands that force matches between bot teams.
// Single matches and plans of N matches (concurrent matches use disjoint bots); each finished match writes a record.
// The harness pairs its teams itself, past the arena queue: how a team gets into the queue is ArenaJoins' part.
// Duels and brawls in the open world are single jobs of their own, up to PvpTestFightTable::MaxFights at once.
class PvpTestMgr
{
public:
    static PvpTestMgr& Instance()
    {
        static PvpTestMgr instance;
        return instance;
    }

    // World thread, once per world tick; returns at once while no job exists
    void Update(uint32 diff);
    // Writes the records of the unfinished jobs as stopped, drops the jobs and joins the record writer (server
    // shutdown logs the bots out anyway)
    void Shutdown();

    static bool HandleArenaCommand(ChatHandler* handler, char const* args);
    // Forced open-world fights (PvpTestFight.cpp): duel <a> <b> and brawl <a,b,...> vs <c,...>
    static bool HandleDuelCommand(ChatHandler* handler, char const* args);
    static bool HandleBrawlCommand(ChatHandler* handler, char const* args);
    // `pillars <bot> a|b` (pathing PA157): in the bot's Ring of Valor match pair a (the gear pillars) or b raised now
    static bool HandlePillarsCommand(ChatHandler* handler, char const* args);
    static bool HandleStatusCommand(ChatHandler* handler, char const* args);
    static bool HandleStopCommand(ChatHandler* handler, char const* args);
    static bool HandlePlanStartCommand(ChatHandler* handler, char const* args);
    static bool HandlePlanStatusCommand(ChatHandler* handler, char const* args);
    static bool HandlePlanStopCommand(ChatHandler* handler, char const* args);

    // The arenas the harness started (G6b: skill growth skips them). Mark: world thread, when a job creates its
    // arena; Take: any thread (the arena's map thread at its end), true once for a marked arena and drops the mark,
    // so a later match on a reused instance id counts again. Mutex-guarded, a handful of ids
    static void MarkHarnessArena(uint32 instanceId, bool harness);
    static bool TakeHarnessArena(uint32 instanceId);
    // Any thread (mutex-guarded): a bot of an open-world fight, from its launch until it is back. It stands in no
    // battleground, so the random bot manager would send it home, revive or teleport it in the middle of the fight
    static bool HoldsForFight(ObjectGuid guid);

private:
    PvpTestMgr() = default;

    static void HoldFighters(std::vector<ObjectGuid> const& members, bool hold);

    void Report(PvpTestArenaJob const& job);
    void ReportFight(PvpTestFightJob const& job);
    static bool HandleFightCommand(ChatHandler* handler, PvpTestFightParams& params);
    void UpdatePlan();
    bool LaunchPlanMatch(std::string& error);
    bool DrawRoster(PvpTestPlan& plan, std::set<ObjectGuid> const& inUse, PvpTestArenaParams& params);
    std::set<ObjectGuid> MembersInUse() const;
    uint32 ActivePlanJobs() const;
    std::string DescribePlan() const;
    void FinishPlan();

    std::vector<std::unique_ptr<PvpTestArenaJob>> _jobs;
    // Open-world fights, beside matches and a plan; each at a place of its own (PvpTestFightRules::MinPlaceDistance)
    std::vector<std::unique_ptr<PvpTestFightJob>> _fightJobs;
    std::unique_ptr<PvpTestPlan> _plan;
    uint32 _planTickMs = 0;
    uint32 _singleCounter = 0;
    std::string _lastPlan;
    std::string _lastResult;
    // The bots of the last finished job, listed by status to show they are out of groups and arenas
    std::vector<ObjectGuid> _lastMembers;
};

#endif
