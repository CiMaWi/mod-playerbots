/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TEST_PROBE_H
#define PLAYERBOTS_TEST_PROBE_H

#include <chrono>
#include <cstddef>
#include <string>

#include "Define.h"
#include "PerfMonitor.h"
#include "TestConstraints.h"

class PlayerbotAI;

// Test-only probe of a test-constrained bot's AI (planning WT63c: bots that wrote no row from the hold on). Callers
// call it only while botAI->testConstraints is set, so a bot outside a test pays one compare. Per bot it counts the
// AI updates, the passes that reach UpdateAIInternal and the engine, and the executed actions (succeeded/failed);
// every 30 s one "[Probe]" line (Engine.cpp) with the bot's state, combat, rpg status and check delay
namespace TestProbe
{
// A case bot's probe only (planning WT63e): a bot the test holds fully (every choice row: the pool beside the cases)
// writes none. One compare
inline bool On(TestConstraints::Set constraints)
{
    return constraints && (constraints & TestConstraints::HOLD) != TestConstraints::HOLD;
}
void Update(PlayerbotAI* botAI, uint32 delayMs);
void Internal(PlayerbotAI* botAI);
void Pass(PlayerbotAI* botAI);
void Act(PlayerbotAI* botAI, std::string const& action, bool executed);
// Planner PN54 (diagnosis, a released bot that picks no status): the idle pass's exit and the plan's answer, one
// "[Probe] <bot> idle" line when the word changes or 30 s after the last one (Engine.cpp)
void Idle(PlayerbotAI* botAI, std::string const& word);

// Planner PN45 (diagnosis, a crowd at one quest): the quest executor's sections, timed per test bot (calls, total and
// longest us), one "[ProbeCost]" line per bot every 30 s (Engine.cpp). Any test constraint counts, a fully held bot's
// too (the crowd's bots are held on their order). Exec is the whole NewRpgDoQuestAction::Execute, Giver its giver
// search, Find the giver value's search (FindQuestGiver), Scan the order's look's grid searches, Pick its pick
enum class Section : uint8
{
    Exec,
    Giver,
    Find,
    Scan,
    Pick
};
constexpr std::size_t SECTIONS = 5;
void Cost(PlayerbotAI* botAI, Section section, uint64 us);

// One section's scope: the bot's counter when it has a test constraint, and a PerfMonitor row (PERF_MON_TOTAL, so a
// [Stall] line names the longest such row) while the monitor is on. Outside a test and the monitor: one compare and
// the monitor's enabled read
class SectionTimer
{
public:
    SectionTimer(PlayerbotAI* botAI, TestConstraints::Set constraints, Section section, char const* row)
        : _botAI(constraints ? botAI : nullptr),
          _scope(row ? sPerfMonitor.acquire(PERF_MON_TOTAL, row) : nullptr),
          _section(section)
    {
        if (_botAI)
            _started = std::chrono::steady_clock::now();
    }
    ~SectionTimer()
    {
        if (_botAI)
            Cost(_botAI, _section,
                 static_cast<uint64>(
                     std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - _started)
                         .count()));
    }
    SectionTimer(SectionTimer const&) = delete;
    SectionTimer& operator=(SectionTimer const&) = delete;

private:
    PlayerbotAI* _botAI;
    PerfMonitorScope _scope;
    Section _section;
    std::chrono::steady_clock::time_point _started{};
};
}  // namespace TestProbe

#endif
