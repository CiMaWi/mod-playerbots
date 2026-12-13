/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STALLLOG_H
#define _PLAYERBOT_STALLLOG_H

#include <cstdint>

#include "StallRecord.h"

class Player;
struct PerformanceData;

// A slow update names its cause (test tools TT27b; world-log.md, Stall). A stall scope opens around work a whole thread
// waits for: a bot's update, its engine's tick, the module's world hook, the random-bot manager's tick. Over
// Playerbots.WorldLog.StallMs at its end it writes a Stall event and a [Stall] line in Playerbots.log, naming the
// longest PerfMonitor operation begun inside it (StallRecord.h); an outer scope stays silent when an inner one wrote.
// The rows that hold other rows are stall scopes themselves (the scope keeps the row), so no wrapper names a stall.
// Nothing is written before startup's end and during the manager's first logins. The core's slow parts of a world
// update (SlowPart) report to the same writer.
class StallScope
{
public:
    // name: a literal, the cause when no timed operation ran inside; row: the scope's PerfMonitor row or null; bot:
    // the player the event is for, null = the enclosing scope's player, or the server (bot 0)
    StallScope(char const* name, PerformanceData* row, Player* bot = nullptr);
    ~StallScope();

    StallScope(StallScope const&) = delete;
    StallScope& operator=(StallScope const&) = delete;

private:
    StallRecord::Record _record;
    PerformanceData* _row;
    uint64_t _startUs = 0;
    bool _open = false;
};

namespace StallLog
{
// The limit at startup and on .reload config (WorldLog::LoadConfig): the scopes', then the core's SlowPart limit and
// hook
void Configure(uint32_t limitMs);
// The random-bot manager's first logins (world thread, every manager tick): nothing is written while they run
void SetRamp(bool ramp);
}  // namespace StallLog

#endif
