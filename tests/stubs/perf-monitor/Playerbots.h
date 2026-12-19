/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTS_STUB_PERFMONITOR_PLAYERBOTS_H
#define PLAYERBOTS_TESTS_STUB_PERFMONITOR_PLAYERBOTS_H

#include <cstdint>

// What src/Bot/Debug/PerfMonitor.cpp takes from Playerbots.h, so tests/perf-monitor-selftest.cpp compiles the real
// monitor without the core: the config switch, the core's integer name and a silent log

typedef std::uint64_t uint64;

struct PerfMonitorTestConfig
{
    bool PerfMonEnabled = true;
};

inline PerfMonitorTestConfig perfMonitorTestConfig;

// Takes the log line's arguments, so the monitor's print uses its variables as in the server
template <typename... Args>
inline void PerfMonitorTestLog(Args const&... /*args*/)
{
}

#define sPlayerbotAIConfig perfMonitorTestConfig
#define LOG_INFO(...) PerfMonitorTestLog(__VA_ARGS__)

#endif
