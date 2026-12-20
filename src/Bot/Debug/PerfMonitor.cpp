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

#include "PerfMonitor.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <sstream>
#include <utility>

#include "JsonUtils.h"
#include "Playerbots.h"
#include "StallRecord.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
std::string MetricName(PerformanceMetric metric)
{
    switch (metric)
    {
        case PERF_MON_TRIGGER:
            return "Trigger";
        case PERF_MON_VALUE:
            return "Value";
        case PERF_MON_ACTION:
            return "Action";
        case PERF_MON_MULTIPLIER:
            return "Mult";
        case PERF_MON_RNDBOT:
            return "RndBot";
        case PERF_MON_TOTAL:
            return "Total";
        default:
            return "?";
    }
}
}  // namespace

namespace
{
static_assert(StallRecord::KINDS == PERF_MON_TOTAL + 1, "a stall record keeps one operation per PerformanceMetric");
static_assert(sizeof(std::size_t) == sizeof(uint64_t), "the row key hash is 64 bits");

constexpr uint64_t HashMultiplier = 0x9e3779b97f4a7c15ull;
constexpr uint64_t MixMultiplier = 0xff51afd7ed558ccdull;
constexpr unsigned MixShift = 33;
constexpr unsigned MidRotate = 21;
constexpr unsigned TailRotate = 42;
constexpr std::size_t HashWord = sizeof(uint64_t);
constexpr std::size_t RowTableInitialSize = 1024;
constexpr std::size_t MaxPooledOperations = 4096;
constexpr uint64_t NsPerSecond = 1000000000ull;
constexpr uint64_t UsPerSecond = 1000000ull;
constexpr uint64_t NsPerUs = 1000;

// The scope clock: QueryPerformanceCounter where it exists (no conversion on a read), else the clock StallRecord::NowUs
// reads, in nanoseconds. Its ticks are process-wide monotonic, so an operation may finish on another thread.
#ifdef _WIN32
uint64_t QueryTickFrequency()
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);

    return static_cast<uint64_t>(frequency.QuadPart);
}

uint64_t NowTicks()
{
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);

    return static_cast<uint64_t>(counter.QuadPart);
}
#else
uint64_t QueryTickFrequency() { return NsPerSecond; }

uint64_t NowTicks()
{
    auto const sinceEpoch = std::chrono::high_resolution_clock::now().time_since_epoch();

    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(sinceEpoch).count());
}
#endif

uint64_t const TickFrequency = QueryTickFrequency();
// Whole nanoseconds per tick when the frequency divides a second (10 MHz: 100), else 0 and the exact division
uint64_t const NsPerTick = NsPerSecond % TickFrequency ? 0 : NsPerSecond / TickFrequency;

// A scope's ticks in nanoseconds
uint64_t TicksToNs(uint64_t ticks)
{
    if (NsPerTick)
        return ticks * NsPerTick;

    return ticks / TickFrequency * NsPerSecond + ticks % TickFrequency * NsPerSecond / TickFrequency;
}

// A tick reading in whole microseconds of the clock StallRecord::NowUs reads (on MSVC both are QueryPerformanceCounter;
// the split into whole seconds and a remainder rounds as the standard library's steady_clock does)
uint64_t TicksToUs(uint64_t ticks)
{
    return ticks / TickFrequency * UsPerSecond + ticks % TickFrequency * UsPerSecond / TickFrequency;
}

// Owned shards: threads get consecutive shards in the order they first record, each one its own, while there are
// more than one left; every later thread shares the last shard (SharedShard), which takes atomic adds, so no count is
// lost however many threads record.
constexpr std::size_t SharedShard = PerformanceData::ShardCount - 1;

std::size_t ThreadShard()
{
    static std::atomic<std::size_t> nextShard{0};
    thread_local std::size_t const shard = std::min(nextShard.fetch_add(1, std::memory_order_relaxed), SharedShard);

    return shard;
}

uint64_t Mix(uint64_t value)
{
    value ^= value >> MixShift;
    value *= MixMultiplier;
    value ^= value >> MixShift;

    return value;
}

uint64_t RotateLeft(uint64_t value, unsigned bits) { return (value << bits) | (value >> (64 - bits)); }

// A cheap key: the name's length and its first, middle and last eight bytes with the parent row and the metric. Two
// names that agree there only share a probe chain; the table still compares the whole name.
std::size_t HashKey(PerformanceMetric metric, PerformanceData const* parent, std::string_view name)
{
    std::size_t const size = name.size();
    uint64_t head = 0;
    uint64_t mid = 0;
    uint64_t tail = 0;
    if (size >= HashWord)
    {
        std::memcpy(&head, name.data(), HashWord);
        std::memcpy(&mid, name.data() + (size - HashWord) / 2, HashWord);
        std::memcpy(&tail, name.data() + size - HashWord, HashWord);
    }
    else if (size)
        std::memcpy(&head, name.data(), size);

    uint64_t hash = head ^ RotateLeft(mid, MidRotate) ^ RotateLeft(tail, TailRotate);
    hash = (hash ^ size) * HashMultiplier;
    hash ^= reinterpret_cast<uintptr_t>(parent) + static_cast<uint64_t>(metric);

    return static_cast<std::size_t>(Mix(hash));
}

// The calling thread's owned shard holds counters of the row's current clear: a shard of an older one is zeroed by
// its owner first, and the generation published after the zeros, so a reader that sees the new generation sees zeros
// or later values, never a count from before the clear.
void SyncShard(PerformanceShard& shard, uint64_t cleared)
{
    if (shard.generation.load(std::memory_order_relaxed) == cleared)
        return;

    shard.minTime.store(0, std::memory_order_relaxed);
    shard.maxTime.store(0, std::memory_order_relaxed);
    shard.totalTime.store(0, std::memory_order_relaxed);
    shard.count.store(0, std::memory_order_relaxed);
    shard.blocks.store(0, std::memory_order_relaxed);
    shard.generation.store(cleared, std::memory_order_release);
}

// The shared shard: several threads write it, so the counters take atomic read-modify-writes
void RecordShared(PerformanceShard& shard, uint64_t elapsed)
{
    if (elapsed > 0)
    {
        uint64_t minTime = shard.minTime.load(std::memory_order_relaxed);
        while ((!minTime || minTime > elapsed) &&
               !shard.minTime.compare_exchange_weak(minTime, elapsed, std::memory_order_relaxed))
        {
        }

        uint64_t maxTime = shard.maxTime.load(std::memory_order_relaxed);
        while (maxTime < elapsed && !shard.maxTime.compare_exchange_weak(maxTime, elapsed, std::memory_order_relaxed))
        {
        }

        shard.totalTime.fetch_add(elapsed, std::memory_order_relaxed);
    }

    shard.count.fetch_add(1, std::memory_order_relaxed);
}

struct RowTableEntry
{
    std::size_t hash = 0;
    PerformanceData const* parent = nullptr;
    PerformanceData* row = nullptr;
    PerformanceMetric metric = PERF_MON_TRIGGER;
};

// Per-thread map from (metric, parent row, name) to the row, so that start() finds its row without the registry mutex
// and without building the row name; only a miss goes to the registry. Rows are never freed, so entries stay valid.
class ThreadRowTable
{
public:
    PerformanceData* Find(std::size_t hash, PerformanceMetric metric, PerformanceData const* parent,
                          std::string_view name) const
    {
        if (_entries.empty())
            return nullptr;

        std::size_t const mask = _entries.size() - 1;
        // The table is at most half full, so the probe always reaches an empty slot
        for (std::size_t i = hash & mask; _entries[i].row; i = (i + 1) & mask)
        {
            RowTableEntry const& entry = _entries[i];
            if (entry.hash == hash && entry.parent == parent && entry.metric == metric && entry.row->Name == name)
                return entry.row;
        }

        return nullptr;
    }

    void Insert(std::size_t hash, PerformanceMetric metric, PerformanceData const* parent, PerformanceData* row)
    {
        if ((_used + 1) * 2 > _entries.size())
            Grow();

        Place({hash, parent, row, metric});
        ++_used;
    }

private:
    void Place(RowTableEntry const& entry)
    {
        std::size_t const mask = _entries.size() - 1;
        std::size_t i = entry.hash & mask;
        while (_entries[i].row)
            i = (i + 1) & mask;

        _entries[i] = entry;
    }

    void Grow()
    {
        std::vector<RowTableEntry> old = std::move(_entries);
        _entries.assign(old.empty() ? RowTableInitialSize : old.size() * 2, RowTableEntry());
        for (RowTableEntry const& entry : old)
            if (entry.row)
                Place(entry);
    }

    std::vector<RowTableEntry> _entries;
    std::size_t _used = 0;
};

thread_local ThreadRowTable threadRows;

// Operations are pooled per thread so that start() does not allocate. finish() may run on another thread than start()
// (the FullTick operation ends at the next UpdateAI of its AI, which can run on another map thread), so an operation
// goes back to the pool of the finishing thread; the cap keeps a one-way flow from growing a pool without bound.
struct OperationPool
{
    ~OperationPool()
    {
        for (PerfMonitorOperation* operation : operations)
            delete operation;
    }

    std::vector<PerfMonitorOperation*> operations;
};

thread_local OperationPool operationPool;

PerfMonitorOperation* AcquireOperation()
{
    std::vector<PerfMonitorOperation*>& operations = operationPool.operations;
    if (operations.empty())
        return new PerfMonitorOperation();

    PerfMonitorOperation* operation = operations.back();
    operations.pop_back();

    return operation;
}

void ReleaseOperation(PerfMonitorOperation* operation)
{
    std::vector<PerfMonitorOperation*>& operations = operationPool.operations;
    if (operations.size() >= MaxPooledOperations)
    {
        delete operation;
        return;
    }

    if (operations.capacity() < MaxPooledOperations)
        operations.reserve(MaxPooledOperations);

    operations.push_back(operation);
}

void PopStack(PerformanceStack& stack, PerformanceData const* data)
{
    if (!stack.empty() && stack.back() == data)
    {
        stack.pop_back();
        return;
    }

    // Not properly nested: drop every entry of that name, as the monitor did when the stack held names
    stack.erase(std::remove_if(stack.begin(), stack.end(),
                               [data](PerformanceData const* entry) { return entry->Name == data->Name; }),
                stack.end());
}
}  // namespace

PerformanceData::PerformanceData(std::string name, std::string chain, uint8_t kind)
    : Name(std::move(name)), Chain(std::move(chain)), Kind(kind)
{
}

void PerformanceData::Record(uint64_t elapsedUs) { RecordNs(elapsedUs * NsPerUs); }

// An owned shard has one writer, its thread, so a counter is raised by a relaxed load and store: on x86-64 a plain
// load, add and store, no locked instruction. A snapshot on another thread reads each counter whole (aligned 64-bit
// atomics), so it sees a recent value of every counter, never half of one; the counters of a row may be a record
// apart from each other in it, which a statistics print does not mind.
void PerformanceData::RecordNs(uint64_t elapsedNs)
{
    std::size_t const index = ThreadShard();
    PerformanceShard& shard = _shards[index];
    if (index == SharedShard)
    {
        RecordShared(shard, elapsedNs);
        return;
    }

    SyncShard(shard, _cleared.load(std::memory_order_relaxed));
    if (elapsedNs > 0)
    {
        uint64_t const minTime = shard.minTime.load(std::memory_order_relaxed);
        if (!minTime || minTime > elapsedNs)
            shard.minTime.store(elapsedNs, std::memory_order_relaxed);

        if (shard.maxTime.load(std::memory_order_relaxed) < elapsedNs)
            shard.maxTime.store(elapsedNs, std::memory_order_relaxed);

        shard.totalTime.store(shard.totalTime.load(std::memory_order_relaxed) + elapsedNs, std::memory_order_relaxed);
    }

    shard.count.store(shard.count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void PerformanceData::CountBlock()
{
    std::size_t const index = ThreadShard();
    PerformanceShard& shard = _shards[index];
    if (index == SharedShard)
    {
        shard.blocks.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    SyncShard(shard, _cleared.load(std::memory_order_relaxed));
    shard.blocks.store(shard.blocks.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

// Sums the shards in nanoseconds and gives microseconds; a minimum or maximum below one microsecond shows as 1, since
// 0 means no timed call
PerformanceSnapshot PerformanceData::Snapshot() const
{
    uint64_t const cleared = _cleared.load(std::memory_order_relaxed);
    PerformanceSnapshot snapshot;
    for (std::size_t index = 0; index < ShardCount; ++index)
    {
        PerformanceShard const& shard = _shards[index];
        // An owned shard not yet zeroed by its thread since the last clear counts as zero
        if (index != SharedShard && shard.generation.load(std::memory_order_acquire) != cleared)
            continue;

        uint64_t const minTime = shard.minTime.load(std::memory_order_relaxed);
        if (minTime && (!snapshot.minTime || snapshot.minTime > minTime))
            snapshot.minTime = minTime;

        snapshot.maxTime = std::max(snapshot.maxTime, shard.maxTime.load(std::memory_order_relaxed));
        snapshot.totalTime += shard.totalTime.load(std::memory_order_relaxed);
        snapshot.count += shard.count.load(std::memory_order_relaxed);
        snapshot.blocks += shard.blocks.load(std::memory_order_relaxed);
    }

    if (snapshot.minTime)
        snapshot.minTime = std::max<uint64_t>(snapshot.minTime / NsPerUs, 1);

    if (snapshot.maxTime)
        snapshot.maxTime = std::max<uint64_t>(snapshot.maxTime / NsPerUs, 1);

    snapshot.totalTime /= NsPerUs;

    return snapshot;
}

// Only the owner writes an owned shard: the clear raises the generation and each owner zeroes its shard at its next
// record. The shared shard takes atomic adds, so it is zeroed here.
void PerformanceData::Clear()
{
    _cleared.fetch_add(1, std::memory_order_relaxed);

    PerformanceShard& shard = _shards[SharedShard];
    shard.minTime.store(0, std::memory_order_relaxed);
    shard.maxTime.store(0, std::memory_order_relaxed);
    shard.totalTime.store(0, std::memory_order_relaxed);
    shard.count.store(0, std::memory_order_relaxed);
    shard.blocks.store(0, std::memory_order_relaxed);
}

bool PerfMonitor::IsEnabled() { return sPlayerbotAIConfig.PerfMonEnabled; }

PerformanceData* PerfMonitor::GetOrCreate(PerformanceMetric metric, PerformanceData const* parent,
                                          std::string_view name)
{
    // Row name: "name" without parents, else "name [parent|grandparent|...]" (innermost parent first)
    std::string label(name);
    std::string chain(name);
    if (parent)
    {
        label.append(" [").append(parent->Chain).append("]");
        chain.append("|").append(parent->Chain);
    }

    std::lock_guard<std::mutex> guard(_registryLock);
    PerformanceData*& row = _rows[metric][label];
    if (!row)
        row = new PerformanceData(std::string(name), std::move(chain), static_cast<uint8_t>(metric));

    return row;
}

PerformanceData* PerfMonitor::Find(PerformanceMetric metric, PerformanceData const* parent, std::string_view name)
{
    std::size_t const hash = HashKey(metric, parent, name);
    if (PerformanceData* row = threadRows.Find(hash, metric, parent, name))
        return row;

    PerformanceData* row = GetOrCreate(metric, parent, name);
    threadRows.Insert(hash, metric, parent, row);

    return row;
}

PerformanceData* PerfMonitor::acquire(PerformanceMetric metric, std::string_view name)
{
    if (!IsEnabled())
        return nullptr;

    return Find(metric, nullptr, name);
}

void PerfMonitor::CountBlock(PerformanceData* data)
{
    if (!data)
        return;

    data->CountBlock();
}

void PerfMonitor::CountCall(PerformanceData* data)
{
    if (!data)
        return;

    data->Record(0);
}

PerfMonitorOperation* PerfMonitor::start(PerformanceMetric metric, std::string_view name, PerformanceStack* stack)
{
    if (!IsEnabled())
        return nullptr;

    PerformanceData const* parent = stack && !stack->empty() ? stack->back() : nullptr;
    return Begin(Find(metric, parent, name), stack);
}

PerfMonitorOperation* PerfMonitor::start(PerformanceMetric metric, std::string_view name, PerformanceStack* stack,
                                         PerformanceData*& row, PerformanceData const*& rowParent)
{
    if (!IsEnabled())
        return nullptr;

    PerformanceData const* parent = stack && !stack->empty() ? stack->back() : nullptr;
    if (!row || rowParent != parent || row->Kind != static_cast<uint8_t>(metric) || row->Name != name)
    {
        row = Find(metric, parent, name);
        rowParent = parent;
    }

    return Begin(row, stack);
}

PerfMonitorOperation* PerfMonitor::Begin(PerformanceData* row, PerformanceStack* stack)
{
    if (stack)
        stack->push_back(row);

    PerfMonitorOperation* operation = AcquireOperation();
    operation->_data = row;
    operation->_stack = stack;
    operation->_stall = StallRecord::innermost;
    operation->_started = NowTicks();

    return operation;
}

PerfMonitor::Snapshots PerfMonitor::TakeSnapshots()
{
    Snapshots snapshots;

    std::lock_guard<std::mutex> guard(_registryLock);
    for (auto const& metricRows : _rows)
    {
        std::map<std::string, PerformanceSnapshot>& rows = snapshots[metricRows.first];
        for (auto const& row : metricRows.second)
            rows[row.first] = row.second->Snapshot();
    }

    return snapshots;
}

void PerfMonitor::PrintStats(bool perTick, bool fullStack)
{
    Snapshots const snapshots = TakeSnapshots();
    if (snapshots.empty())
        return;

    if (!perTick)
    {
        float updateAITotalTime = 0;
        auto const totals = snapshots.find(PERF_MON_TOTAL);
        if (totals != snapshots.end())
            for (auto const& row : totals->second)
                if (row.first.find("PlayerbotAI::UpdateAIInternal") != std::string::npos)
                    updateAITotalTime += static_cast<float>(row.second.totalTime);

        LOG_INFO(
            "playerbots",
            "--------------------------------------[TOTAL BOT]------------------------------------------------------");
        LOG_INFO("playerbots",
                 "percentage     time  |     min ..     max (      avg  of      count) - type      : name");
        LOG_INFO(
            "playerbots",
            "-------------------------------------------------------------------------------------------------------");

        for (auto const& metricRows : snapshots)
        {
            PerformanceMetric const metric = metricRows.first;
            std::map<std::string, PerformanceSnapshot> const& pdMap = metricRows.second;

            std::string const key = MetricName(metric);

            std::vector<std::string> names;

            for (auto const& row : pdMap)
            {
                if (key == "Total" && row.first.find("PlayerbotAI::UpdateAIInternal") == std::string::npos)
                    continue;

                names.push_back(row.first);
            }

            std::sort(names.begin(), names.end(), [&pdMap](std::string const& i, std::string const& j)
                      { return pdMap.at(i).totalTime < pdMap.at(j).totalTime; });

            uint64 typeTotalTime = 0;
            uint64 typeMinTime = 0xffffffffu;
            uint64 typeMaxTime = 0;
            uint64 typeCount = 0;
            uint64 typeBlocks = 0;
            for (auto const& name : names)
            {
                PerformanceSnapshot const& pd = pdMap.at(name);
                typeTotalTime += pd.totalTime;
                typeCount += pd.count;
                typeBlocks += pd.blocks;
                if (typeMinTime > pd.minTime)
                    typeMinTime = pd.minTime;
                if (typeMaxTime < pd.maxTime)
                    typeMaxTime = pd.maxTime;
                float perc = (float)pd.totalTime / updateAITotalTime * 100.0f;
                float time = (float)pd.totalTime / 1000000.0f;
                float minTime = (float)pd.minTime / 1000.0f;
                float maxTime = (float)pd.maxTime / 1000.0f;
                float avg = (float)pd.totalTime / (float)pd.count / 1000.0f;
                std::string disName = name;
                if (!fullStack && disName.find("|") != std::string::npos)
                    disName = disName.substr(0, disName.find("|")) + "]";

                bool show = perc >= 0.1f || avg >= 0.25f || pd.maxTime > 1000;
                if (metric == PERF_MON_MULTIPLIER)
                {
                    if (pd.blocks)
                        disName += " [blocked " + std::to_string(pd.blocks) + "]";

                    show = show || pd.blocks > 0 || perc >= 0.01f;
                }

                if (show)
                {
                    LOG_INFO("playerbots",
                             "{:7.3f}% {:10.3f}s | {:7.1f} .. {:7.1f} ({:10.3f} of {:10d}) - {:6}    : {}", perc, time,
                             minTime, maxTime, avg, pd.count, key.c_str(), disName.c_str());
                }
            }
            float tPerc = (float)typeTotalTime / (float)updateAITotalTime * 100.0f;
            float tTime = (float)typeTotalTime / 1000000.0f;
            float tMinTime = (float)typeMinTime / 1000.0f;
            float tMaxTime = (float)typeMaxTime / 1000.0f;
            float tAvg = (float)typeTotalTime / (float)typeCount / 1000.0f;
            std::string totalName = "Total";
            if (metric == PERF_MON_MULTIPLIER && typeBlocks)
                totalName += " [blocked " + std::to_string(typeBlocks) + "]";

            LOG_INFO("playerbots", "{:7.3f}% {:10.3f}s | {:7.1f} .. {:7.1f} ({:10.3f} of {:10d}) - {:6}    : {}", tPerc,
                     tTime, tMinTime, tMaxTime, tAvg, typeCount, key.c_str(), totalName.c_str());
            LOG_INFO("playerbots", " ");
        }
    }
    else
    {
        auto const totals = snapshots.find(PERF_MON_TOTAL);
        if (totals == snapshots.end() || !totals->second.count("PlayerbotAIBase::FullTick"))
        {
            LOG_INFO("playerbots", "Performance monitor: no PlayerbotAIBase::FullTick sample yet");
            return;
        }

        PerformanceSnapshot const& fullTick = totals->second.at("PlayerbotAIBase::FullTick");
        float fullTickCount = static_cast<float>(fullTick.count);
        float fullTickTotalTime = static_cast<float>(fullTick.totalTime);

        LOG_INFO(
            "playerbots",
            "---------------------------------------[PER TICK]------------------------------------------------------");
        LOG_INFO("playerbots",
                 "percentage     time  |     min ..     max (      avg  of      count) - type      : name");
        LOG_INFO(
            "playerbots",
            "-------------------------------------------------------------------------------------------------------");

        for (auto const& metricRows : snapshots)
        {
            PerformanceMetric const metric = metricRows.first;
            std::map<std::string, PerformanceSnapshot> const& pdMap = metricRows.second;

            std::string const key = MetricName(metric);

            std::vector<std::string> names;

            for (auto const& row : pdMap)
            {
                names.push_back(row.first);
            }

            std::sort(names.begin(), names.end(), [&pdMap](std::string const& i, std::string const& j)
                      { return pdMap.at(i).totalTime < pdMap.at(j).totalTime; });

            uint64 typeTotalTime = 0;
            uint64 typeMinTime = 0xffffffffu;
            uint64 typeMaxTime = 0;
            uint64 typeCount = 0;
            uint64 typeBlocks = 0;
            for (auto const& name : names)
            {
                PerformanceSnapshot const& pd = pdMap.at(name);
                typeTotalTime += pd.totalTime;
                typeCount += pd.count;
                typeBlocks += pd.blocks;
                if (typeMinTime > pd.minTime)
                    typeMinTime = pd.minTime;
                if (typeMaxTime < pd.maxTime)
                    typeMaxTime = pd.maxTime;
                float perc = (float)pd.totalTime / fullTickTotalTime * 100.0f;
                float time = (float)pd.totalTime / fullTickCount / 1000.0f;
                float minTime = (float)pd.minTime / 1000.0f;
                float maxTime = (float)pd.maxTime / 1000.0f;
                float avg = (float)pd.totalTime / (float)pd.count / 1000.0f;
                float amount = (float)pd.count / fullTickCount;
                std::string disName = name;
                if (!fullStack && disName.find("|") != std::string::npos)
                    disName = disName.substr(0, disName.find("|")) + "]";
                bool show = perc >= 0.1f || avg >= 0.25f || pd.maxTime > 1000;
                if (metric == PERF_MON_MULTIPLIER)
                {
                    if (pd.blocks)
                        disName += " [blocked " + std::to_string(pd.blocks) + "]";

                    show = show || pd.blocks > 0 || perc >= 0.01f;
                }

                if (show)
                {
                    LOG_INFO("playerbots",
                             "{:7.3f}% {:9.3f}ms | {:7.1f} .. {:7.1f} ({:10.3f} of {:10.2f}) - {:6}    : {}", perc,
                             time, minTime, maxTime, avg, amount, key.c_str(), disName.c_str());
                }
            }
            if (metric != PERF_MON_TOTAL)
            {
                float tPerc = (float)typeTotalTime / (float)fullTickTotalTime * 100.0f;
                float tTime = (float)typeTotalTime / fullTickCount / 1000.0f;
                float tMinTime = (float)typeMinTime / 1000.0f;
                float tMaxTime = (float)typeMaxTime / 1000.0f;
                float tAvg = (float)typeTotalTime / (float)typeCount / 1000.0f;
                float tAmount = (float)typeCount / fullTickCount;
                std::string totalName = "Total";
                if (metric == PERF_MON_MULTIPLIER && typeBlocks)
                    totalName += " [blocked " + std::to_string(typeBlocks) + "]";

                LOG_INFO("playerbots", "{:7.3f}% {:9.3f}ms | {:7.1f} .. {:7.1f} ({:10.3f} of {:10.2f}) - {:6}    : {}",
                         tPerc, tTime, tMinTime, tMaxTime, tAvg, tAmount, key.c_str(), totalName.c_str());
            }
            LOG_INFO("playerbots", " ");
        }
    }
}

void PerfMonitor::DumpJson(bool perTick)
{
    Snapshots const snapshots = TakeSnapshots();
    if (snapshots.empty())
        return;

    struct Sample
    {
        std::string name;
        uint64 totalTime;
        uint64 minTime;
        uint64 maxTime;
        uint64 count;
        uint64 blocks;
    };

    std::map<PerformanceMetric, std::vector<Sample>> samples;
    for (auto const& metric : snapshots)
    {
        std::vector<Sample>& rows = samples[metric.first];
        for (auto const& entry : metric.second)
        {
            PerformanceSnapshot const& pd = entry.second;
            rows.push_back({entry.first, pd.totalTime, pd.minTime, pd.maxTime, pd.count, pd.blocks});
        }

        std::sort(rows.begin(), rows.end(), [](Sample const& i, Sample const& j) { return i.totalTime > j.totalTime; });
    }

    double updateAiTotalTime = 0.0;
    double fullTickTotalTime = 0.0;
    double fullTickCount = 0.0;
    auto const totals = samples.find(PERF_MON_TOTAL);
    if (totals != samples.end())
    {
        for (Sample const& row : totals->second)
        {
            if (row.name.find("PlayerbotAI::UpdateAIInternal") != std::string::npos)
                updateAiTotalTime += static_cast<double>(row.totalTime);

            if (row.name == "PlayerbotAIBase::FullTick")
            {
                fullTickTotalTime = static_cast<double>(row.totalTime);
                fullTickCount = static_cast<double>(row.count);
            }
        }
    }

    double const denominator = perTick ? fullTickTotalTime : updateAiTotalTime;

    char stamp[32] = "";
    std::time_t const now = std::time(nullptr);
    if (std::tm const* utc = std::gmtime(&now))
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", utc);

    std::ostringstream out;
    out << "{\n";
    out << "  \"generatedAt\": " << static_cast<uint64>(now) << ",\n";
    out << "  \"generatedAtUtc\": \"" << stamp << "\",\n";
    out << "  \"mode\": \"" << (perTick ? "tick" : "total") << "\",\n";
    out << "  \"enabled\": " << (sPlayerbotAIConfig.PerfMonEnabled ? "true" : "false") << ",\n";
    out << "  \"timeUnit\": \"microseconds\",\n";
    out << "  \"fullTickCount\": " << static_cast<uint64>(fullTickCount) << ",\n";
    out << "  \"fullTickTotalTime\": " << static_cast<uint64>(fullTickTotalTime) << ",\n";
    out << "  \"updateAiTotalTime\": " << static_cast<uint64>(updateAiTotalTime) << ",\n";
    out << "  \"metrics\": [\n";

    bool firstMetric = true;
    for (auto const& metric : samples)
    {
        if (!firstMetric)
            out << ",\n";
        firstMetric = false;

        out << "    {\n";
        out << "      \"type\": \"" << MetricName(metric.first) << "\",\n";

        if (metric.first != PERF_MON_TOTAL)
        {
            uint64 typeTotalTime = 0;
            uint64 typeMinTime = 0;
            uint64 typeMaxTime = 0;
            uint64 typeCount = 0;
            uint64 typeBlocks = 0;
            bool firstSample = true;
            for (Sample const& row : metric.second)
            {
                typeTotalTime += row.totalTime;
                typeCount += row.count;
                typeBlocks += row.blocks;
                if (firstSample || typeMinTime > row.minTime)
                    typeMinTime = row.minTime;
                if (typeMaxTime < row.maxTime)
                    typeMaxTime = row.maxTime;
                firstSample = false;
            }

            out << "      \"totalTime\": " << typeTotalTime << ",\n";
            out << "      \"count\": " << typeCount << ",\n";
            out << "      \"blocks\": " << typeBlocks << ",\n";
            out << "      \"minTime\": " << typeMinTime << ",\n";
            out << "      \"maxTime\": " << typeMaxTime << ",\n";
            out << "      \"avgTime\": "
                << JsonRatio(static_cast<double>(typeTotalTime), static_cast<double>(typeCount)) << ",\n";
            out << "      \"percent\": "
                << JsonNumber(denominator > 0.0 ? static_cast<double>(typeTotalTime) / denominator * 100.0 : 0.0)
                << ",\n";
            out << "      \"timePerTick\": " << JsonRatio(static_cast<double>(typeTotalTime), fullTickCount) << ",\n";
            out << "      \"callsPerTick\": " << JsonRatio(static_cast<double>(typeCount), fullTickCount) << ",\n";
        }

        out << "      \"rows\": [\n";

        bool firstRow = true;
        for (Sample const& row : metric.second)
        {
            if (!firstRow)
                out << ",\n";
            firstRow = false;

            out << "        {\"name\": \"" << JsonEscape(row.name) << "\"";
            out << ", \"totalTime\": " << row.totalTime;
            out << ", \"count\": " << row.count;
            out << ", \"blocks\": " << row.blocks;
            out << ", \"minTime\": " << row.minTime;
            out << ", \"maxTime\": " << row.maxTime;
            out << ", \"avgTime\": " << JsonRatio(static_cast<double>(row.totalTime), static_cast<double>(row.count));
            out << ", \"percent\": "
                << JsonNumber(denominator > 0.0 ? static_cast<double>(row.totalTime) / denominator * 100.0 : 0.0);
            out << ", \"timePerTick\": " << JsonRatio(static_cast<double>(row.totalTime), fullTickCount);
            out << ", \"callsPerTick\": " << JsonRatio(static_cast<double>(row.count), fullTickCount);
            out << "}";
        }

        out << (firstRow ? "" : "\n") << "      ]\n";
        out << "    }";
    }

    out << (firstMetric ? "" : "\n") << "  ]\n";
    out << "}\n";

    std::string const path = LogsJsonPath(perTick ? "pmon_tick.json" : "pmon_total.json");

    WriteJsonFile(path, out.str(), "Performance monitor");
}

void PerfMonitor::Reset()
{
    // A record that runs during the reset may count before or after it; a row is never freed, so nothing dangles
    std::lock_guard<std::mutex> guard(_registryLock);
    for (auto const& metricRows : _rows)
        for (auto const& row : metricRows.second)
            row.second->Clear();
}

void PerfMonitorOperation::finish()
{
    uint64_t const elapsedNs = TicksToNs(NowTicks() - _started);
    _data->RecordNs(elapsedNs);
    // One pointer test while no stall scope was open at the start
    if (_stall)
        StallRecord::Note(_stall, _data->Kind, _data->Name.c_str(), TicksToUs(_started), elapsedNs / NsPerUs);

    if (_stack)
        PopStack(*_stack, _data);

    ReleaseOperation(this);
}

PerfMonitorScope::PerfMonitorScope(PerformanceData* data) : data(data)
{
    if (!data)
        return;

    stall = StallRecord::innermost;
    started = NowTicks();
}

PerfMonitorScope::~PerfMonitorScope()
{
    if (!data)
        return;

    uint64_t const elapsedNs = TicksToNs(NowTicks() - started);
    data->RecordNs(elapsedNs);
    if (stall)
        StallRecord::Note(stall, data->Kind, data->Name.c_str(), TicksToUs(started), elapsedNs / NsPerUs);
}
