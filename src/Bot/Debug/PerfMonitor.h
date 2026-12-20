/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

/*
 * Ported from the CMaNGOS playerbots project (https://github.com/cmangos/playerbots), GPL v2,
 * with modifications for AzerothCore.
 * Original authors:
 *   ike3 <ike@email.org> - original author
 *   Sebastiaan Keek (mostlikely4r) <sebastiaan.keek@gmail.com>
 */

#ifndef PLAYERBOTS_PERFMONITOR_H
#define PLAYERBOTS_PERFMONITOR_H

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct PerformanceData;

namespace StallRecord
{
struct Record;
}

// The rows of the operations a bot has started and not finished yet, innermost last
typedef std::vector<PerformanceData*> PerformanceStack;

struct PerformanceSnapshot
{
    uint64_t minTime = 0;
    uint64_t maxTime = 0;
    uint64_t totalTime = 0;
    uint64_t count = 0;
    uint64_t blocks = 0;
};

// Each thread records into its own shard (its own cache line), so the map threads neither lock nor share a line;
// readers sum the shards. The shard of a thread is fixed; the last one is shared by every thread past the others and
// takes atomic adds (see PerfMonitor.cpp). Times are in nanoseconds; a snapshot gives microseconds.
constexpr std::size_t PerfMonitorCacheLineSize = 64;

struct alignas(PerfMonitorCacheLineSize) PerformanceShard
{
    std::atomic<uint64_t> minTime{0};
    std::atomic<uint64_t> maxTime{0};
    std::atomic<uint64_t> totalTime{0};
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> blocks{0};
    // The row's clear this shard's counters belong to: an owned shard is zeroed by its own thread (PerfMonitor.cpp)
    std::atomic<uint64_t> generation{0};
};

// One row of the monitor. Rows are created by the PerfMonitor registry and never freed, so the pointers that values,
// multipliers and performance stacks keep stay valid; Reset zeroes them in place.
struct PerformanceData
{
    static constexpr std::size_t ShardCount = 32;

    PerformanceData(std::string name, std::string chain, uint8_t kind);

    // One call of elapsedUs microseconds (0: a call with no time of its own)
    void Record(uint64_t elapsedUs);
    void RecordNs(uint64_t elapsedNs);
    void CountBlock();
    PerformanceSnapshot Snapshot() const;
    void Clear();

    // Plain operation name; a child operation lists it in its own row name
    std::string const Name;
    // What the row name of a child operation puts between its brackets: this name, then the names of the parents
    std::string const Chain;
    // Its PerformanceMetric: a stall record keeps the longest operation per kind (StallRecord.h)
    uint8_t const Kind;

private:
    // Raised by Clear; an owned shard of an older generation counts as zero until its thread records again
    std::atomic<uint64_t> _cleared{0};
    std::array<PerformanceShard, ShardCount> _shards;
};

enum PerformanceMetric
{
    PERF_MON_TRIGGER,
    PERF_MON_VALUE,
    PERF_MON_ACTION,
    PERF_MON_MULTIPLIER,
    PERF_MON_RNDBOT,
    PERF_MON_TOTAL
};

class PerfMonitorOperation
{
public:
    void finish();

private:
    friend class PerfMonitor;

    PerformanceData* _data = nullptr;
    PerformanceStack* _stack = nullptr;
    // The thread's innermost stall record at the start (StallRecord::Note)
    StallRecord::Record const* _stall = nullptr;
    // Clock ticks (PerfMonitor.cpp NowTicks)
    uint64_t _started = 0;
};

class PerfMonitorScope
{
public:
    explicit PerfMonitorScope(PerformanceData* data);
    ~PerfMonitorScope();

    PerfMonitorScope(PerfMonitorScope const&) = delete;
    PerfMonitorScope& operator=(PerfMonitorScope const&) = delete;

private:
    PerformanceData* data;
    StallRecord::Record const* stall = nullptr;
    // Clock ticks (PerfMonitor.cpp NowTicks)
    uint64_t started = 0;
};

class PerfMonitor
{
public:
    static PerfMonitor& instance()
    {
        static PerfMonitor instance;

        return instance;
    }

    static bool IsEnabled();

    PerfMonitorOperation* start(PerformanceMetric metric, std::string_view name, PerformanceStack* stack = nullptr);
    // Logic cost LG15: the same, for a caller that keeps its last row and that row's parent (an Action or Trigger
    // object): the row is looked up only when the parent, the name or the metric differ from the kept row's (a row
    // is unique per metric, parent and name and never freed, so the kept one is the one the lookup would give)
    PerfMonitorOperation* start(PerformanceMetric metric, std::string_view name, PerformanceStack* stack,
                                PerformanceData*& row, PerformanceData const*& rowParent);
    PerformanceData* acquire(PerformanceMetric metric, std::string_view name);
    static void CountBlock(PerformanceData* data);
    // One call with no time of its own: raises `count` as a timed row does (the scheduler's rows, QS33)
    static void CountCall(PerformanceData* data);
    void PrintStats(bool perTick = false, bool fullStack = false);
    void DumpJson(bool perTick = false);
    void Reset();

private:
    typedef std::map<PerformanceMetric, std::map<std::string, PerformanceSnapshot>> Snapshots;

    PerfMonitor() = default;
    virtual ~PerfMonitor() = default;

    PerfMonitor(PerfMonitor const&) = delete;
    PerfMonitor& operator=(PerfMonitor const&) = delete;

    PerfMonitor(PerfMonitor&&) = delete;
    PerfMonitor& operator=(PerfMonitor&&) = delete;

    PerformanceData* Find(PerformanceMetric metric, PerformanceData const* parent, std::string_view name);
    static PerfMonitorOperation* Begin(PerformanceData* row, PerformanceStack* stack);
    PerformanceData* GetOrCreate(PerformanceMetric metric, PerformanceData const* parent, std::string_view name);
    Snapshots TakeSnapshots();

    std::map<PerformanceMetric, std::map<std::string, PerformanceData*>> _rows;
    std::mutex _registryLock;
};

#define sPerfMonitor PerfMonitor::instance()

#endif
