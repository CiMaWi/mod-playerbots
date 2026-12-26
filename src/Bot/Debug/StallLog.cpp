/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StallLog.h"

#include <array>
#include <atomic>
#include <string>

#include "EventLog.h"
#include "Log.h"
#include "NewRpgInfo.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SlowPart.h"
#include "StringFormat.h"
#include "WorldLogStatus.h"

// After the project's headers: windows.h defines macros
#ifdef _WIN32
#include <windows.h>
// psapi.h needs windows.h first
#include <psapi.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace
{
// 0 until the first configuration at startup: no scope opens a record before it
std::atomic<uint32_t> s_limitMs{0};
// From startup until the random-bot manager's first logins are done
std::atomic<bool> s_ramp{true};

// The thread's CPU time is a system call. A scope that opens within one step of Windows' thread clock (about 15.6 ms)
// of the thread's last read takes that read, so a scope's CPU can include up to one step from before it opened.
constexpr uint64_t CPU_READ_US = 15000;

struct CpuRead
{
    uint64_t wallUs = 0;
    uint64_t cpuNs = 0;
    uint32_t faults = 0;
};

thread_local CpuRead lastCpuRead;

// Logic cost LH11: page faults so far. Windows counts them per process only, so there the figure of a scope holds what
// every thread faulted during it; Linux counts the thread's own. 0 where the platform cannot tell
#ifdef _WIN32
constexpr char const* FAULT_WORDS = "process page faults";
#else
constexpr char const* FAULT_WORDS = "thread page faults";
#endif

uint32_t PageFaults()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        return counters.PageFaultCount;
#elif defined(__linux__)
    rusage usage{};
    if (!getrusage(RUSAGE_THREAD, &usage))
        return static_cast<uint32_t>(usage.ru_minflt + usage.ru_majflt);
#endif
    return 0;
}

CpuRead const& CpuAtOpen(uint64_t nowUs)
{
    if (nowUs - lastCpuRead.wallUs >= CPU_READ_US)
    {
        lastCpuRead.cpuNs = SlowPart::ThreadCpuNanos();
        lastCpuRead.faults = PageFaults();
        lastCpuRead.wallUs = nowUs;
    }

    return lastCpuRead;
}

// PerformanceMetric's words, as the pmon report prints them
constexpr std::array<char const*, StallRecord::KINDS> KIND_WORDS = {"Trigger", "Value",  "Action",
                                                                    "Mult",    "RndBot", "Total"};

void Write(StallRecord::Record const& record, uint32 wallMs, uint32 cpuMs, uint32 faults)
{
    char const* const cause = StallRecord::Cause(record);
    std::string longest;
    for (std::size_t kind = 0; kind < StallRecord::KINDS; ++kind)
    {
        StallRecord::Longest const& operation = record.longest[kind];
        if (operation.name)
            longest += Acore::StringFormat("; {} {} {} ms", KIND_WORDS[kind], operation.name, operation.us / 1000);
    }

    Player* const bot = static_cast<Player*>(record.owner);
    if (!bot)
    {
        EventLog::EmitAt(0, WorldLogFormat::Place{}, EventLog::EventType::Stall, cause, cpuMs, wallMs);
        LOG_INFO("playerbots", "[Stall] server {}: {} ms wall, {} ms cpu, {} {}, cause {}{}", record.name, wallMs,
                 cpuMs, faults, FAULT_WORDS, cause, longest);
        return;
    }

    EventLog::Emit(bot, EventLog::EventType::Stall, cause, cpuMs, wallMs);
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    char const* const status =
        botAI ? WorldLog::NewRpgStatusWord(static_cast<int32_t>(botAI->rpgInfo.GetStatus())) : "none";
    LOG_INFO("playerbots",
             "[Stall] {} ({}) map {} zone {} level {} {}{}{} {}: {} ms wall, {} ms cpu, {} {}, cause {}{}",
             bot->GetName(), bot->GetGUID().GetCounter(), bot->GetMapId(), bot->GetZoneId(), bot->GetLevel(), status,
             bot->IsInCombat() ? ", combat" : "", bot->IsAlive() ? "" : ", dead", record.name, wallMs, cpuMs, faults,
             FAULT_WORDS, cause, longest);
}

// SlowPart::Hook: a slow part of the core's world update, on the world thread
void WriteCorePart(char const* name, uint32 wallMs, uint32 cpuMs)
{
    if (s_ramp.load(std::memory_order_relaxed))
        return;

    EventLog::EmitAt(0, WorldLogFormat::Place{}, EventLog::EventType::Stall, name, cpuMs, wallMs);
    LOG_INFO("playerbots", "[Stall] server core {}: {} ms wall, {} ms cpu", name, wallMs, cpuMs);
}
}  // namespace

StallScope::StallScope(char const* name, PerformanceData* row, Player* bot) : _row(row)
{
    uint32_t const limitMs = s_limitMs.load(std::memory_order_relaxed);
    if (!row && !limitMs)
        return;

    _startUs = StallRecord::NowUs();
    if (!limitMs)
        return;

    StallRecord::Open(_record, name, bot, _startUs);
    CpuRead const& read = CpuAtOpen(_startUs);
    _record.cpuStartNs = read.cpuNs;
    _record.faultsStart = read.faults;
    _open = true;
}

StallScope::~StallScope()
{
    if (!_row && !_open)
        return;

    uint64_t const nowUs = StallRecord::NowUs();
    if (_row)
        _row->Record(nowUs - _startUs);

    // Closed whatever the ramp, so the thread's records stay in order
    if (!_open || !StallRecord::Close(_record, nowUs, s_limitMs.load(std::memory_order_relaxed)) ||
        s_ramp.load(std::memory_order_relaxed))
        return;

    // 0 where the platform cannot tell
    uint64_t const cpuNowNs = SlowPart::ThreadCpuNanos();
    uint64_t const cpuNs = cpuNowNs > _record.cpuStartNs ? cpuNowNs - _record.cpuStartNs : 0;
    // Unsigned: right across a wrap of the count
    uint32_t const faults = PageFaults() - _record.faultsStart;
    Write(_record, static_cast<uint32>((nowUs - _startUs) / 1000), static_cast<uint32>(cpuNs / 1000000), faults);
}

void StallLog::Configure(uint32_t limitMs)
{
    s_limitMs.store(limitMs, std::memory_order_relaxed);
    // The core reads its limit after its hook: the limit first
    SlowPart::LimitMs = limitMs;
    SlowPart::Hook = &WriteCorePart;
}

void StallLog::SetRamp(bool ramp) { s_ramp.store(ramp, std::memory_order_relaxed); }
