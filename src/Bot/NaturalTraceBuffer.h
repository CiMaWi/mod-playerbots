/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NATURALTRACEBUFFER_H
#define _PLAYERBOT_NATURALTRACEBUFFER_H

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Define.h"

// The rows of the natural tracer (NaturalTrace.h), from a traced unit's buffer to the bytes of its file, free of core
// objects so tests/natural-trace-selftest.cpp proves them offline: who is traced, when a row is due, the caps, and the
// two formats.
namespace NaturalTraceBuffer
{
// Lock-free marks by guid counter: a hook takes the registry lock only for a unit whose bucket is marked (at most
// MaxUnits units in 4096 buckets, so an untraced unit almost never gets past this test)
constexpr uint32 MarkBuckets = 4096;
// A unit's rows go to the writer in batches of this many (2 s of pos rows), and at the end of its trace
constexpr size_t FlushRows = 20;

// Ms since a start; modular, so exact across the wrap of getMSTime (getMSTimeDiff is one short there)
inline uint32 Elapsed(uint32 start, uint32 now) { return now - start; }

enum class RowKind : uint8
{
    Start,
    Pos,
    Target,
    CastStart,
    CastFinish,
    Cancel,
    Interrupt,
    Move,
    Truncated,
    End,
    Press
};

char const* KindName(RowKind kind);

// One row: plain values only, formatted on the writer thread. The fields by kind:
//   start: Source, Side, Spell = class id, Flag = a bot, Extra = the interval in ms, Skill = the bot's hidden
//          skill (0 = none or a real player)
//   pos: X Y Z O, MoveFlags, Moving, Spline, Speed (run), Target, Victim, Health, Spell = the current cast (channel
//        first, 0 = none), CastState, Extra = elapsed ms of a cast (-1 = none, a channel), Extra2 = remaining ms
//   target: Target (0 = none); cast_start: Spell, Target, Extra = cast time ms; cast_finish: Spell, Target
//   cancel: Spell, Flag = by the caster; interrupt: Spell; mv: Extra = opcode, MoveFlags, X Y Z O
//   truncated: no fields; end: Extra = rows kept, Extra2 = rows dropped
//   press: Spell, Extra = gc, the global cooldown left right after prepare in ms (0 = off it), Extra2 = bz, how long
//          the own cast or channel keeps the caster busy in ms; a bot's button the moment newly asked for (Pace.h):
//          Hold = hd, the drawn hold in ms (0: not held), and only when it was held Waited = wl, the ms from wanted
//          to pressed
struct Row
{
    uint32 Ms = 0;
    RowKind Kind = RowKind::Pos;
    uint8 Health = 0;
    uint8 CastState = 0;
    uint8 Skill = 0;
    char Side = 0;
    bool Moving = false;
    bool Spline = false;
    bool Flag = false;
    uint32 MoveFlags = 0;
    uint32 Spell = 0;
    int32 Extra = 0;
    int32 Extra2 = 0;
    int32 Hold = -1;    // -1: none
    int32 Waited = -1;  // -1: none
    uint64 Guid = 0;
    uint64 Target = 0;
    uint64 Victim = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
    float Speed = 0.0f;
    char const* Source = "";
};

// Where the rows of a trace go, made at its start on the map thread and shared by its batches. JSONL (G0e): the file
// <Directory>trace-<Date>.jsonl. Binary (G0i): the file <Directory><File>, Directory = <root>/<instance>/<YYYY-MM-DD>/;
// Instance and StartUnixMs go into the header of a new file. The units of one binary match share the place of the
// match's first start (Tracer::Insert), so its day folder and header fields are fixed per match.
struct Place
{
    std::string Directory;
    std::string Date;
    bool Binary = false;
    std::string File;
    std::string Instance;
    uint64 StartUnixMs = 0;
};

using PlacePtr = std::shared_ptr<Place const>;

// The rows of one unit on their way to the file, with the unit's start source and interval (the header fields of a
// binary file this batch creates)
struct Batch
{
    std::string MatchId;
    PlacePtr Where;
    char const* Source = "";
    uint32 Interval = 0;
    std::vector<Row> Rows;
};

struct UnitState
{
    std::string MatchId;
    PlacePtr Where;
    char const* Source = "";
    uint32 StartMs = 0;
    uint32 Interval = 100;
    uint32 MaxRows = 0;
    // Ms since the start at which the next pos slot opens (a missed slot is not back-filled)
    uint32 NextDue = 0;
    // The last row's ms: rows of a unit never go back in time
    uint32 LastMs = 0;
    uint64 LastTarget = 0;
    uint32 Rows = 0;
    uint32 Dropped = 0;
    bool Truncated = false;
    std::vector<Row> Buffer;
};

enum class AddResult : uint8
{
    Added,
    Exists,
    Full
};

// The registry of traced units and their buffers. One instance is live (the hooks'), the suite makes its own with a
// fake clock and a sink that keeps the batches.
class Tracer
{
public:
    using Sink = std::function<void(Batch&&)>;
    using ClockFn = std::function<uint32()>;

    Tracer(std::atomic<uint32>& live, Sink sink, ClockFn clock)
        : _live(live), _sink(std::move(sink)), _clock(std::move(clock))
    {
    }

    // Lock-free: false for a unit that is certainly not traced
    bool Marked(uint64 guid) const { return _marks[guid % MarkBuckets].load(std::memory_order_relaxed) != 0; }

    AddResult Add(uint64 guid, std::string matchId, PlacePtr where, Row start, uint32 maxUnits, uint32 interval,
                  uint32 maxRows)
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_units.count(guid))
            return AddResult::Exists;

        if (_units.size() >= maxUnits)
        {
            ++Refused;
            return AddResult::Full;
        }

        Insert(guid, std::move(matchId), std::move(where), start, interval, maxRows);
        return AddResult::Added;
    }

    // The sample of a traced unit: a target row when the target changed, a pos row (read by read) when the unit's
    // next slot is due. False when the unit is not traced.
    template <typename Read>
    bool Offer(uint64 guid, uint64 target, Read&& read)
    {
        Batch batch;
        {
            std::lock_guard<std::mutex> guard(_lock);
            auto const found = _units.find(guid);
            if (found == _units.end())
                return false;

            UnitState& state = found->second;
            uint32 const elapsed = Elapsed(state.StartMs, _clock());
            if (target != state.LastTarget)
            {
                state.LastTarget = target;
                Row row;
                row.Kind = RowKind::Target;
                row.Target = target;
                if (Push(guid, state, row, elapsed))
                    ++EventRows;
            }

            if (elapsed >= state.NextDue)
            {
                state.NextDue = (elapsed / state.Interval + 1) * state.Interval;
                Row row;
                row.Kind = RowKind::Pos;
                read(row);
                row.Target = target;
                if (Push(guid, state, row, elapsed))
                    ++PosRows;
            }

            TakeIfFull(state, batch);
        }

        if (!batch.Rows.empty())
            _sink(std::move(batch));

        return true;
    }

    // An event row of a traced unit (any thread: the time is read under the lock)
    void Event(uint64 guid, Row row)
    {
        Batch batch;
        {
            std::lock_guard<std::mutex> guard(_lock);
            auto const found = _units.find(guid);
            if (found == _units.end())
                return;

            UnitState& state = found->second;
            bool const move = row.Kind == RowKind::Move;
            if (Push(guid, state, row, Elapsed(state.StartMs, _clock())))
                ++(move ? MoveRows : EventRows);

            TakeIfFull(state, batch);
        }

        if (!batch.Rows.empty())
            _sink(std::move(batch));
    }

    bool Remove(uint64 guid)
    {
        std::vector<Batch> batches;
        {
            std::lock_guard<std::mutex> guard(_lock);
            auto const found = _units.find(guid);
            if (found == _units.end())
                return false;

            Close(found, batches);
        }

        Send(batches);
        return true;
    }

    // The traces of a match end (an empty id: none); the number ended
    uint32 EndMatch(std::string const& matchId)
    {
        if (matchId.empty())
            return 0;

        std::vector<Batch> batches;
        {
            std::lock_guard<std::mutex> guard(_lock);
            for (auto itr = _units.begin(); itr != _units.end();)
            {
                if (itr->second.MatchId == matchId)
                    itr = Close(itr, batches);
                else
                    ++itr;
            }
        }

        Send(batches);
        return static_cast<uint32>(batches.size());
    }

    uint32 Clear()
    {
        std::vector<Batch> batches;
        {
            std::lock_guard<std::mutex> guard(_lock);
            for (auto itr = _units.begin(); itr != _units.end();)
                itr = Close(itr, batches);
        }

        Send(batches);
        return static_cast<uint32>(batches.size());
    }

    size_t Count()
    {
        std::lock_guard<std::mutex> guard(_lock);
        return _units.size();
    }

    std::atomic<uint64> Started{0};
    std::atomic<uint64> Ended{0};
    std::atomic<uint64> PosRows{0};
    std::atomic<uint64> EventRows{0};
    std::atomic<uint64> MoveRows{0};
    std::atomic<uint64> Refused{0};
    std::atomic<uint64> TruncatedUnits{0};
    std::atomic<uint64> DroppedRows{0};

    // The binary matches with a traced unit (their shared places)
    size_t Matches()
    {
        std::lock_guard<std::mutex> guard(_lock);
        return _matches.size();
    }

private:
    using Units = std::unordered_map<uint64, UnitState>;

    // A binary match's place and its traced units
    struct MatchPlace
    {
        PlacePtr Where;
        uint32 Units = 0;
    };

    // The lock is held and the unit is not traced: its state, start row, mark and count
    void Insert(uint64 guid, std::string matchId, PlacePtr where, Row& start, uint32 interval, uint32 maxRows)
    {
        UnitState& state = _units[guid];
        // One binary file per match: a unit of a match with a traced unit takes the match's place (day, header)
        auto const match = matchId.empty() ? _matches.end() : _matches.find(matchId);
        if (match != _matches.end())
        {
            ++match->second.Units;
            state.Where = match->second.Where;
        }
        else
        {
            if (where->Binary && !matchId.empty())
                _matches[matchId] = MatchPlace{where, 1};

            state.Where = std::move(where);
        }

        state.MatchId = std::move(matchId);
        state.Source = start.Source;
        state.StartMs = _clock();
        state.Interval = std::max<uint32>(interval, 1);
        state.MaxRows = maxRows;
        state.Buffer.reserve(FlushRows + 2);
        start.Kind = RowKind::Start;
        start.Extra = static_cast<int32>(state.Interval);
        Push(guid, state, start, 0);
        _marks[guid % MarkBuckets].fetch_add(1, std::memory_order_relaxed);
        _live.store(static_cast<uint32>(_units.size()), std::memory_order_relaxed);
        ++Started;
    }

    // The lock is held: stamps and appends a row; false when the unit's row cap dropped it (the first dropped row
    // leaves a "truncated" row instead)
    bool Push(uint64 guid, UnitState& state, Row& row, uint32 elapsed)
    {
        row.Guid = guid;
        row.Ms = std::max(elapsed, state.LastMs);
        state.LastMs = row.Ms;
        if (state.Truncated || state.Rows >= state.MaxRows)
        {
            ++state.Dropped;
            ++DroppedRows;
            if (!state.Truncated)
            {
                state.Truncated = true;
                ++TruncatedUnits;
                row.Kind = RowKind::Truncated;
                state.Buffer.push_back(row);
            }

            return false;
        }

        state.Buffer.push_back(row);
        ++state.Rows;
        return true;
    }

    // The lock is held: a full buffer leaves for the writer once the lock is released
    static void TakeIfFull(UnitState& state, Batch& batch)
    {
        if (state.Buffer.size() < FlushRows)
            return;

        batch.MatchId = state.MatchId;
        batch.Where = state.Where;
        batch.Source = state.Source;
        batch.Interval = state.Interval;
        batch.Rows.swap(state.Buffer);
        state.Buffer.reserve(FlushRows + 2);
    }

    // The lock is held: the end row (never dropped), the last batch, the mark; returns the next entry
    Units::iterator Close(Units::iterator itr, std::vector<Batch>& batches)
    {
        UnitState& state = itr->second;
        Row end;
        end.Kind = RowKind::End;
        end.Guid = itr->first;
        end.Ms = std::max(Elapsed(state.StartMs, _clock()), state.LastMs);
        end.Extra = static_cast<int32>(state.Rows);
        end.Extra2 = static_cast<int32>(state.Dropped);
        state.Buffer.push_back(end);
        if (!state.MatchId.empty())
        {
            auto const match = _matches.find(state.MatchId);
            if (match != _matches.end() && match->second.Where == state.Where && !--match->second.Units)
                _matches.erase(match);
        }

        Batch batch;
        batch.MatchId = std::move(state.MatchId);
        batch.Where = std::move(state.Where);
        batch.Source = state.Source;
        batch.Interval = state.Interval;
        batch.Rows = std::move(state.Buffer);
        batches.push_back(std::move(batch));
        _marks[itr->first % MarkBuckets].fetch_sub(1, std::memory_order_relaxed);
        itr = _units.erase(itr);
        _live.store(static_cast<uint32>(_units.size()), std::memory_order_relaxed);
        ++Ended;
        return itr;
    }

    void Send(std::vector<Batch>& batches)
    {
        for (Batch& batch : batches)
            _sink(std::move(batch));
    }

    std::atomic<uint32>& _live;
    Sink _sink;
    ClockFn _clock;
    std::mutex _lock;
    Units _units;
    std::unordered_map<std::string, MatchPlace> _matches;
    std::array<std::atomic<uint16>, MarkBuckets> _marks{};
};

// The JSON object of a row; matchJson is the quoted match id
std::string RowJson(Row const& row, std::string const& matchJson);
// The JSON lines of a batch
std::string BatchText(Batch const& batch, std::string const& matchJson);

// G0i: the binary format v1 (decoded by the hub's tools/lib/natural-trace.js). Little endian, written byte by byte, so
// the layout does not depend on the host.
constexpr uint16 TraceFormatVersion = 1;
constexpr size_t BlockHeadBytes = 9;
constexpr size_t BlockLengthAt = 5;
constexpr size_t SafeNameLength = 120;

// The header of a new binary file: magic, version, flags, its size, the match's wall clock start and interval, match
// id, instance, source (of the unit whose batch creates the file), then the field table
std::string HeaderBytes(std::string const& matchId, std::string const& instance, char const* source, uint32 interval,
                        uint64 startUnixMs);
// One block of one unit's rows: u8 type, u32 unit guid counter, u32 payload bytes, the rows
std::string BlockBytes(std::vector<Row> const& rows);
// A file name part: every character outside [A-Za-z0-9._-] becomes _, at most 120 characters (the hub's safeName)
std::string SafeName(std::string const& text);
}  // namespace NaturalTraceBuffer

#endif
