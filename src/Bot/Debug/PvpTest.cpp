/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTest.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <unordered_set>

#include "Chat.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StringFormat.h"
#include "WorldSession.h"

using namespace PvpTestUtil;

namespace
{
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

bool PvpTestMgr::HoldsForFight(ObjectGuid guid)
{
    std::vector<std::unique_ptr<PvpTestFightJob>> const& jobs = Instance()._fightJobs;
    return std::any_of(jobs.begin(), jobs.end(),
                       [guid](std::unique_ptr<PvpTestFightJob> const& job)
                       {
                           std::vector<ObjectGuid> const members = job->AllMembers();
                           return std::find(members.begin(), members.end(), guid) != members.end();
                       });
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
