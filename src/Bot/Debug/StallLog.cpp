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
};

thread_local CpuRead lastCpuRead;

uint64_t CpuAtOpen(uint64_t nowUs)
{
    if (nowUs - lastCpuRead.wallUs >= CPU_READ_US)
    {
        lastCpuRead.cpuNs = SlowPart::ThreadCpuNanos();
        lastCpuRead.wallUs = nowUs;
    }

    return lastCpuRead.cpuNs;
}

// PerformanceMetric's words, as the pmon report prints them
constexpr std::array<char const*, StallRecord::KINDS> KIND_WORDS = {"Trigger", "Value",  "Action",
                                                                    "Mult",    "RndBot", "Total"};

void Write(StallRecord::Record const& record, uint32 wallMs, uint32 cpuMs)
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
        LOG_INFO("playerbots", "[Stall] server {}: {} ms wall, {} ms cpu, cause {}{}", record.name, wallMs, cpuMs,
                 cause, longest);
        return;
    }

    EventLog::Emit(bot, EventLog::EventType::Stall, cause, cpuMs, wallMs);
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    char const* const status =
        botAI ? WorldLog::NewRpgStatusWord(static_cast<int32_t>(botAI->rpgInfo.GetStatus())) : "none";
    LOG_INFO("playerbots", "[Stall] {} ({}) map {} zone {} level {} {}{}{} {}: {} ms wall, {} ms cpu, cause {}{}",
             bot->GetName(), bot->GetGUID().GetCounter(), bot->GetMapId(), bot->GetZoneId(), bot->GetLevel(), status,
             bot->IsInCombat() ? ", combat" : "", bot->IsAlive() ? "" : ", dead", record.name, wallMs, cpuMs, cause,
             longest);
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
    _record.cpuStartNs = CpuAtOpen(_startUs);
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
    Write(_record, static_cast<uint32>((nowUs - _startUs) / 1000), static_cast<uint32>(cpuNs / 1000000));
}

void StallLog::Configure(uint32_t limitMs)
{
    s_limitMs.store(limitMs, std::memory_order_relaxed);
    // The core reads its limit after its hook: the limit first
    SlowPart::LimitMs = limitMs;
    SlowPart::Hook = &WriteCorePart;
}

void StallLog::SetRamp(bool ramp) { s_ramp.store(ramp, std::memory_order_relaxed); }
