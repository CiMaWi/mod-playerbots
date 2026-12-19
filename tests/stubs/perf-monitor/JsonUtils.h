/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTS_STUB_PERFMONITOR_JSONUTILS_H
#define PLAYERBOTS_TESTS_STUB_PERFMONITOR_JSONUTILS_H

#include <string>

// src/Util/JsonUtils.h's names for tests/perf-monitor-selftest.cpp: the monitor's JSON dump writes nothing there

inline std::string JsonEscape(std::string const& value) { return value; }
inline std::string JsonNumber(double /*value*/) { return "0"; }
inline std::string JsonRatio(double /*value*/, double /*total*/) { return "0"; }
inline std::string LogsJsonPath(std::string const& filename) { return filename; }
inline bool WriteJsonFile(std::string const& /*path*/, std::string const& /*content*/, char const* /*context*/)
{
    return false;
}

#endif
