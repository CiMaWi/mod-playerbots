/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STALLRECORD_H
#define _PLAYERBOT_STALLRECORD_H

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

// What a slow piece of a thread's work did (test tools TT27b): a stall scope (StallLog.h) opens a record, and each
// PerfMonitor operation that begins and ends inside it is kept when it is the longest of its kind so far. At the
// scope's end, over the limit, the scope writes; an outer scope writes nothing once an inner one on its thread did.
// Game-free: tests/stall-record-selftest.cpp checks the rules the server runs.
namespace StallRecord
{
// PerformanceMetric's kinds (PerfMonitor.cpp checks the count)
constexpr std::size_t KINDS = 6;

struct Longest
{
    char const* name = nullptr;  // a PerfMonitor row's name; rows are never freed
    uint64_t us = 0;
};

struct Record
{
    char const* name = nullptr;  // the scope's own name: the cause when no operation ran inside
    void* owner = nullptr;       // the player the scope belongs to, null = the server (StallLog reads it)
    Record* outer = nullptr;
    uint64_t openedUs = 0;
    uint64_t cpuStartNs = 0;
    uint32_t faultsStart = 0;  // StallLog's page fault count at the opening; it wraps
    bool innerWrote = false;
    std::array<Longest, KINDS> longest{};
};

// The innermost open record of this thread
inline thread_local Record* innermost = nullptr;

// PerfMonitor's clock (PerfMonitor.cpp Now): an operation's start and a record's opening compare on it
inline uint64_t NowUs()
{
    return static_cast<uint64_t>(
        std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::high_resolution_clock::now())
            .time_since_epoch()
            .count());
}

// An inner scope without an owner belongs to the enclosing one's
inline void Open(Record& record, char const* name, void* owner, uint64_t nowUs)
{
    record.name = name;
    record.outer = innermost;
    record.owner = owner ? owner : (innermost ? innermost->owner : nullptr);
    record.openedUs = nowUs;
    innermost = &record;
}

// An operation's end, on the ending thread. It counts in the record that was innermost when it began (begunIn) while
// that record is still open on this thread and opened before it began: an operation that ends on another thread or
// after its scope, or that began before any scope (a FullTick from the last update), counts nowhere.
inline void Note(Record const* begunIn, std::size_t kind, char const* name, uint64_t startedUs, uint64_t elapsedUs)
{
    for (Record* record = innermost; record; record = record->outer)
    {
        if (record != begunIn)
            continue;

        Longest& longest = record->longest[kind];
        if (record->openedUs <= startedUs && elapsedUs > longest.us)
            longest = {name, elapsedUs};

        return;
    }
}

// Closes the innermost record: true when it writes, its wall time strictly over the limit (in whole ms, as the core's
// SlowPart) and no inner scope wrote. Its longest operations go to the outer record, which then writes nothing if
// this one or one inside it did.
inline bool Close(Record& record, uint64_t nowUs, uint32_t limitMs)
{
    innermost = record.outer;
    bool const writes = !record.innerWrote && (nowUs - record.openedUs) / 1000 > limitMs;
    if (Record* outer = record.outer)
    {
        outer->innerWrote = outer->innerWrote || record.innerWrote || writes;
        for (std::size_t kind = 0; kind < KINDS; ++kind)
            if (record.longest[kind].us > outer->longest[kind].us)
                outer->longest[kind] = record.longest[kind];
    }

    return writes;
}

// The stall's cause: the longest operation of any kind begun inside, else the scope's own name. The rows that hold
// other rows (an update, the engine's tick, the world hook) are stall scopes, not operations, so they never name one.
inline char const* Cause(Record const& record)
{
    Longest const* cause = nullptr;
    for (Longest const& longest : record.longest)
        if (longest.name && (!cause || longest.us > cause->us))
            cause = &longest;

    return cause ? cause->name : record.name;
}
}  // namespace StallRecord

#endif
