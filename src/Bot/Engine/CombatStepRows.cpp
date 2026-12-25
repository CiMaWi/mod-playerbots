/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatStepRows.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace CombatStepRows
{
namespace
{
struct Timed
{
    float relevance;
    bool check;
    std::uint64_t ns;
};

// The thread's measured step; `rows` keeps its room between steps
thread_local bool measuring = false;
thread_local std::vector<Timed> rows;

// The engine's follow-up pushes (prerequisite, alternative, again) lie at most this far above their row's relevance
// (the window of spec::RowOfRelevance): the pressed row itself is not below the press
constexpr float FOLLOW_UP = 0.005f;

PerformanceData* Row(std::atomic<PerformanceData*>& slot, char const* name)
{
    PerformanceData* data = slot.load(std::memory_order_relaxed);
    if (!data)
    {
        data = sPerfMonitor.acquire(PERF_MON_TOTAL, name);
        slot.store(data, std::memory_order_relaxed);
    }
    return data;
}

PerformanceData* StepRow()
{
    static std::atomic<PerformanceData*> slot{nullptr};
    return Row(slot, "Engine tick: combat");
}
}  // namespace

Step::Step(bool combat)
    : _on(combat && PerfMonitor::IsEnabled()), _outer(measuring), _first(rows.size()), _scope(_on ? StepRow() : nullptr)
{
    measuring = _on;
}

Step::~Step()
{
    measuring = _outer;
    rows.resize(_first);
}

void Step::Pressed(float rank)
{
    if (!_on)
        return;

    std::uint64_t ns = 0;
    std::uint64_t checks = 0;
    for (std::size_t index = _first; index < rows.size(); ++index)
    {
        Timed const& row = rows[index];
        if (row.relevance >= rank - FOLLOW_UP)
            continue;

        ns += row.ns;
        checks += row.check ? 1 : 0;
    }

    static std::atomic<PerformanceData*> timeSlot{nullptr};
    static std::atomic<PerformanceData*> countSlot{nullptr};
    Row(timeSlot, "Combat step: rows below press")->RecordNs(ns);
    Row(countSlot, "Combat step: rows below press count")->Record(checks);
}

TableRow::TableRow(float relevance, bool check) : _on(measuring), _check(check), _relevance(relevance)
{
    if (_on)
        _started = Clock::now();
}

TableRow::~TableRow()
{
    if (!_on)
        return;

    auto const spent = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - _started);
    rows.push_back({_relevance, _check, static_cast<std::uint64_t>(spent.count())});
}

PerformanceData* UsefulRow()
{
    static std::atomic<PerformanceData*> slot{nullptr};
    return measuring ? Row(slot, "Combat step: isUseful") : nullptr;
}

PerformanceData* PossibleRow()
{
    static std::atomic<PerformanceData*> slot{nullptr};
    return measuring ? Row(slot, "Combat step: isPossible") : nullptr;
}

PerformanceData* AuraRow()
{
    static std::atomic<PerformanceData*> inStep{nullptr};
    static std::atomic<PerformanceData*> outside{nullptr};
    if (measuring)
        return Row(inStep, "Combat step: aura by name");

    return PerfMonitor::IsEnabled() ? Row(outside, "Aura by name") : nullptr;
}
}  // namespace CombatStepRows
