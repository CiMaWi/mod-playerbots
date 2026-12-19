// Standalone check of the performance monitor (src/Bot/Debug/PerfMonitor.cpp, logic cost LG2), compiled with stubs for
// the config switch and the JSON writer (tests/stubs/perf-monitor): a row is found again for the same metric, parent
// and name and never for another; a scripted sequence counts as the old compare-and-swap Record did; threads add up
// with no count lost, past the shard count too; a clear zeroes every shard; the clock converts as the stall record's.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "PerfMonitor.cpp"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

bool Same(char const* a, char const* b) { return a && b && std::strcmp(a, b) == 0; }

bool Equal(PerformanceSnapshot const& a, PerformanceSnapshot const& b)
{
    return a.minTime == b.minTime && a.maxTime == b.maxTime && a.totalTime == b.totalTime && a.count == b.count &&
           a.blocks == b.blocks;
}

// The monitor's Record before LG2, in microseconds: the oracle for counts and sums
struct OldShard
{
    std::atomic<uint64_t> minTime{0};
    std::atomic<uint64_t> maxTime{0};
    std::atomic<uint64_t> totalTime{0};
    std::atomic<uint64_t> count{0};
};

void OldRecord(OldShard& shard, uint64_t elapsed)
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

PerformanceSnapshot OldSnapshot(OldShard const& shard)
{
    PerformanceSnapshot snapshot;
    snapshot.minTime = shard.minTime.load();
    snapshot.maxTime = shard.maxTime.load();
    snapshot.totalTime = shard.totalTime.load();
    snapshot.count = shard.count.load();

    return snapshot;
}

// The row an operation of that name records into under the stack's innermost row
PerformanceData* RowOf(PerformanceMetric metric, std::string_view name, PerformanceStack& stack)
{
    PerfMonitorOperation* operation = sPerfMonitor.start(metric, name, &stack);
    PerformanceData* row = stack.back();
    operation->finish();

    return row;
}

PerformanceData* RowOnAnotherThread(PerformanceMetric metric, std::string_view name, PerformanceData* parent)
{
    PerformanceData* row = nullptr;
    std::thread thread(
        [&]()
        {
            PerformanceStack stack;
            if (parent)
                stack.push_back(parent);

            row = RowOf(metric, name, stack);
        });
    thread.join();

    return row;
}

// Starts every thread before any records, so they run side by side
void RunTogether(std::size_t threads, std::function<void()> const& work)
{
    std::atomic<bool> go{false};
    std::vector<std::thread> running;
    for (std::size_t i = 0; i < threads; ++i)
        running.emplace_back(
            [&]()
            {
                while (!go.load())
                    std::this_thread::yield();

                work();
            });

    go.store(true);
    for (std::thread& thread : running)
        thread.join();
}
}  // namespace

int main()
{
    // Row identity: the thread's table finds the registry's row for the same metric, parent and name, and only then
    {
        PerformanceStack stack;
        PerformanceData* const plain = RowOf(PERF_MON_TRIGGER, "check mount state", stack);
        Check(stack.empty(), "finish pops the operation's row");
        Check(RowOf(PERF_MON_TRIGGER, "check mount state", stack) == plain, "a repeat finds the same row");
        Check(RowOnAnotherThread(PERF_MON_TRIGGER, "check mount state", nullptr) == plain,
              "another thread's first lookup (the registry) gives the same row");
        Check(plain->Name == "check mount state" && plain->Chain == "check mount state", "a row without a parent");
        Check(RowOf(PERF_MON_ACTION, "check mount state", stack) != plain, "another metric: another row");

        PerfMonitorOperation* const parentOne = sPerfMonitor.start(PERF_MON_ACTION, "parent one", &stack);
        PerformanceData* const parentRow = stack.back();
        PerformanceData* const underOne = RowOf(PERF_MON_TRIGGER, "check mount state", stack);
        Check(underOne != plain, "another parent: another row");
        Check(underOne->Chain == "check mount state|parent one", "a child's chain names its parent");
        Check(RowOf(PERF_MON_TRIGGER, "check mount state", stack) == underOne, "the same parent: the same row");
        Check(RowOnAnotherThread(PERF_MON_TRIGGER, "check mount state", parentRow) == underOne,
              "the same parent on another thread: the same row");
        parentOne->finish();

        PerfMonitorOperation* const parentTwo = sPerfMonitor.start(PERF_MON_ACTION, "parent two", &stack);
        PerformanceData* const underTwo = RowOf(PERF_MON_TRIGGER, "check mount state", stack);
        Check(underTwo != underOne && underTwo != plain, "a second parent: a third row");
        parentTwo->finish();
        Check(stack.empty(), "the parents popped");

        // Names the cheap hash cannot tell apart (same length, same first, middle and last eight bytes)
        PerformanceData* const first = RowOf(PERF_MON_TRIGGER, "abcdefghXijklmnopqYrstuvwxy", stack);
        PerformanceData* const second = RowOf(PERF_MON_TRIGGER, "abcdefghZijklmnopqWrstuvwxy", stack);
        Check(first != second, "names equal at every hashed byte: two rows");
        Check(RowOf(PERF_MON_TRIGGER, "abcdefghXijklmnopqYrstuvwxy", stack) == first &&
                  RowOf(PERF_MON_TRIGGER, "abcdefghZijklmnopqWrstuvwxy", stack) == second,
              "colliding names each find their own row again");
        Check(RowOf(PERF_MON_TRIGGER, "a", stack) != RowOf(PERF_MON_TRIGGER, "b", stack), "short names differ");
        Check(RowOf(PERF_MON_TRIGGER, "", stack) == RowOf(PERF_MON_TRIGGER, "", stack), "an empty name is a row");

        // Enough rows to grow the table several times, many on one probe chain
        std::vector<std::string> names;
        std::vector<PerformanceData*> rows;
        for (int i = 0; i < 5000; ++i)
        {
            names.push_back("row " + std::string(i % 7, '-') + std::to_string(i) + " tail end");
            rows.push_back(RowOf(PERF_MON_VALUE, names.back(), stack));
        }

        bool allFound = true;
        bool allNamed = true;
        for (std::size_t i = 0; i < names.size(); ++i)
        {
            allFound = allFound && RowOf(PERF_MON_VALUE, names[i], stack) == rows[i];
            allNamed = allNamed && rows[i]->Name == names[i];
        }

        Check(allFound && allNamed, "5000 rows after the table grew: each name finds its own row");
    }

    // A scripted sequence counts as the old Record did, in microseconds and in nanoseconds
    {
        uint64_t const sequence[] = {0, 1, 5, 3, 0};
        OldShard oracle;
        PerformanceData* const us = sPerfMonitor.acquire(PERF_MON_TOTAL, "sequence us");
        PerformanceData* const ns = sPerfMonitor.acquire(PERF_MON_TOTAL, "sequence ns");
        for (uint64_t elapsed : sequence)
        {
            OldRecord(oracle, elapsed);
            us->Record(elapsed);
            ns->RecordNs(elapsed * 1000);
        }

        PerformanceSnapshot const old = OldSnapshot(oracle);
        Check(old.count == 5 && old.totalTime == 9 && old.minTime == 1 && old.maxTime == 5, "the oracle's sums");
        Check(Equal(us->Snapshot(), old), "Record(us) equals the old Record");
        Check(Equal(ns->Snapshot(), old), "RecordNs equals it in whole microseconds");

        PerformanceData* const calls = sPerfMonitor.acquire(PERF_MON_TOTAL, "calls only");
        PerfMonitor::CountCall(calls);
        PerfMonitor::CountCall(calls);
        PerformanceSnapshot const counted = calls->Snapshot();
        Check(counted.count == 2 && !counted.minTime && !counted.maxTime && !counted.totalTime,
              "CountCall counts a call and no time");

        PerformanceData* const tiny = sPerfMonitor.acquire(PERF_MON_TOTAL, "sub microsecond");
        tiny->RecordNs(300);
        PerformanceSnapshot const small = tiny->Snapshot();
        Check(small.count == 1 && small.minTime == 1 && small.maxTime == 1 && small.totalTime == 0,
              "a timed call under a microsecond keeps a minimum and maximum of 1");
        tiny->RecordNs(700);
        Check(tiny->Snapshot().totalTime == 1, "sub-microsecond calls add up");

        PerfMonitor::CountBlock(calls);
        Check(calls->Snapshot().blocks == 1, "a block counts");
    }

    // Threads on owned shards add up while a reader sees whole, growing counts
    {
        constexpr uint64_t Records = 200000;
        PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "threads");
        std::atomic<bool> done{false};
        bool monotone = true;
        bool consistent = true;
        std::thread reader(
            [&]()
            {
                uint64_t last = 0;
                while (!done.load())
                {
                    PerformanceSnapshot const snapshot = row->Snapshot();
                    monotone = monotone && snapshot.count >= last;
                    consistent = consistent && snapshot.count <= 4 * Records && snapshot.totalTime <= 4 * Records;
                    last = snapshot.count;
                }
            });
        RunTogether(4,
                    [&]()
                    {
                        for (uint64_t i = 0; i < Records; ++i)
                            row->RecordNs(1000);
                    });
        done.store(true);
        reader.join();

        PerformanceSnapshot const snapshot = row->Snapshot();
        Check(snapshot.count == 4 * Records && snapshot.totalTime == 4 * Records, "four threads add up exactly");
        Check(snapshot.minTime == 1 && snapshot.maxTime == 1, "their minimum and maximum");
        Check(monotone && consistent, "a concurrent reader sees growing, whole counts");
    }

    // A clear zeroes the owned shards, those of threads that never record again included (these threads still get
    // owned shards: the overflow block below runs later)
    {
        PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "cleared");
        RunTogether(3, [&]() { row->RecordNs(2000); });
        row->RecordNs(4000);
        Check(row->Snapshot().count == 4, "recorded before the clear");
        row->Clear();
        Check(Equal(row->Snapshot(), PerformanceSnapshot()), "the clear zeroes owned and shared shards");
        row->RecordNs(3000);
        PerformanceSnapshot const after = row->Snapshot();
        Check(after.count == 1 && after.totalTime == 3 && after.minTime == 3 && after.maxTime == 3,
              "the next record starts from zero");

        sPerfMonitor.Reset();
        Check(Equal(row->Snapshot(), PerformanceSnapshot()), "Reset clears every row");
        Check(row->Snapshot().count == 0 && sPerfMonitor.acquire(PERF_MON_TOTAL, "threads")->Snapshot().count == 0,
              "Reset clears the rows of other threads");

        // A clear while a thread records: right after it the row holds only what came after it
        std::atomic<bool> stop{false};
        std::thread recorder(
            [&]()
            {
                while (!stop.load())
                    row->RecordNs(1000);
            });
        int compared = 0;
        bool small = true;
        for (int i = 0; i < 200; ++i)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            uint64_t const before = row->Snapshot().count;
            row->Clear();
            uint64_t const afterClear = row->Snapshot().count;
            if (before > 1000)
            {
                ++compared;
                small = small && afterClear < before;
            }
        }

        stop.store(true);
        recorder.join();
        Check(compared > 0 && small, "a clear under a running record keeps no count from before it");
    }

    // More threads than shards: the threads past the owned shards share the last one and lose nothing
    {
        constexpr uint64_t Records = 20000;
        std::size_t const threads = PerformanceData::ShardCount + 8;
        PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "overflow");
        RunTogether(threads,
                    [&]()
                    {
                        for (uint64_t i = 0; i < Records; ++i)
                        {
                            row->RecordNs((i % 5 + 1) * 1000);
                            if (i % 10 == 0)
                                row->CountBlock();
                        }
                    });

        PerformanceSnapshot const snapshot = row->Snapshot();
        Check(snapshot.count == threads * Records, "every record of " + std::to_string(threads) + " threads counts");
        Check(snapshot.totalTime == threads * Records / 5 * 15, "every microsecond counts");
        Check(snapshot.blocks == threads * Records / 10, "every block counts");
        Check(snapshot.minTime == 1 && snapshot.maxTime == 5, "minimum and maximum across shards");
        row->Clear();
        Check(Equal(row->Snapshot(), PerformanceSnapshot()), "a clear zeroes the shared shard too");
    }

    // The clock: ticks convert as the stall record's clock reads, and a finished operation records its time
    {
        uint64_t const before = StallRecord::NowUs();
        uint64_t const now = TicksToUs(NowTicks());
        uint64_t const after = StallRecord::NowUs();
        Check(before <= now && now <= after, "a tick reading lies on StallRecord::NowUs's clock");
        Check(TicksToNs(TickFrequency) == NsPerSecond && TicksToUs(TickFrequency) == UsPerSecond,
              "one second of ticks");
        uint64_t const large = uint64_t(1) << 62;
        Check(TicksToUs(large + TickFrequency) == TicksToUs(large) + UsPerSecond, "large readings do not overflow");

        PerformanceStack stack;
        StallRecord::Record record;
        StallRecord::Open(record, "scope", nullptr, StallRecord::NowUs());
        PerfMonitorOperation* const operation = sPerfMonitor.start(PERF_MON_ACTION, "timed action", &stack);
        PerformanceData* const row = stack.back();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        operation->finish();
        StallRecord::Close(record, StallRecord::NowUs(), 1000000);
        PerformanceSnapshot const snapshot = row->Snapshot();
        Check(snapshot.count == 1 && snapshot.totalTime >= 2000 && snapshot.totalTime < 2000000,
              "a 2 ms operation records about 2 ms");
        Check(Same(record.longest[PERF_MON_ACTION].name, "timed action") &&
                  record.longest[PERF_MON_ACTION].us == snapshot.totalTime,
              "the stall record notes it with its start on its own clock");

        PerformanceData* const scoped = sPerfMonitor.acquire(PERF_MON_TOTAL, "scope row");
        {
            PerfMonitorScope const scope(scoped);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Check(scoped->Snapshot().count == 1 && scoped->Snapshot().totalTime >= 1000, "a scope records its time");

        perfMonitorTestConfig.PerfMonEnabled = false;
        Check(!sPerfMonitor.start(PERF_MON_ACTION, "off", &stack) && !sPerfMonitor.acquire(PERF_MON_TOTAL, "off") &&
                  stack.empty(),
              "off: no operation, no row");
        perfMonitorTestConfig.PerfMonEnabled = true;
    }

    std::cout << "perf-monitor: " << passed << " passed, " << failed << " failed\n";

    return failed ? 1 : 0;
}
