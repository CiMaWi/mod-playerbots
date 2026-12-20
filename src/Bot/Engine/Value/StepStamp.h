/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEPSTAMP_H
#define PLAYERBOTS_STEPSTAMP_H

#include <atomic>
#include <cstdint>

// Logic cost LG6 (LG.10): the step stamp. A value that opts in (StepKeptValue.h) keeps its result while the stamp it
// was computed under stands, instead of computing it at every read. The stamp is open only while the bot's engine
// chooses inside Engine::DoNextAction: its triggers, the actions' isUseful and isPossible, the multipliers. An action
// runs with the stamp closed (Engine::ListenAndExecute), so every read inside an action, and every read after
// something the action changed, computes fresh; the stamp reopens with a new serial when the action returns. Outside a
// step (orders, chat, another bot's reads, a direct ExecuteAction) it is closed. Serials come from one counter for all
// threads, so no two openings share one; the owner (the bot's AI) is part of the stamp, so a value of another bot read
// inside this bot's step computes fresh. Player-free for the selftest (step-stamp-selftest.cpp)
namespace StepStamp
{
// What a kept result is checked against at a read: the stamp's serial (0: closed) and the clocks a computation may read
// (the ms clock, getMSTime, and the wall clock's second, time()): a result kept across a tick of either is computed
// again, so a window that ends between two reads ends for the kept result too
struct Moment
{
    std::uint64_t serial{0};
    std::uint32_t ms{0};
    std::int64_t second{0};
};

// A kept result's stamp: it holds at a read while it was taken under an open stamp equal to the read's
inline bool Holds(Moment const& kept, Moment const& now)
{
    return kept.serial != 0 && kept.serial == now.serial && kept.ms == now.ms && kept.second == now.second;
}

// What a read did: computed (and kept), answered by the kept result, or (value_shadow) computed and compared
enum class ReadKind : std::uint8_t
{
    Computed,
    Kept,
    Compared
};

// The keep of one value: the stamp its result was computed under and, under value_shadow, the result the keep would
// answer with. Read leaves in `value` what the value returns
template <class T>
struct Keeper
{
    Moment kept;
    T shadow{};

    // compute(): the value's computation; differs(kept, fresh): a read the keep would have answered gave another result
    template <class Compute, class Differs>
    ReadKind Read(T& value, Moment const& now, bool shadowOn, Compute&& compute, Differs&& differs)
    {
        bool const holds = Holds(kept, now);
        if (holds && !shadowOn)
            return ReadKind::Kept;

        value = compute();
        if (holds)
        {
            if (!(shadow == value))
                differs(shadow, value);
            return ReadKind::Compared;
        }
        kept = now;
        if (shadowOn)
            shadow = value;
        return ReadKind::Computed;
    }

    // Set and Reset: the next read computes
    void Drop() { kept = Moment{}; }
};

struct Current
{
    void const* owner{nullptr};
    std::uint64_t serial{0};
};

// The stamp of this thread: a bot's step runs on its map thread from start to end
inline thread_local Current current;

inline std::uint64_t NextSerial()
{
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

// The open stamp's serial for `owner`'s values; 0 when closed or another bot's step is open
inline std::uint64_t Of(void const* owner) { return owner && current.owner == owner ? current.serial : 0; }

// After a scope: an open stamp before it reopens with a new serial (the scope may have changed what values read), a
// closed one stays closed
inline Current Reopened(Current const& before) { return before.serial ? Current{before.owner, NextSerial()} : before; }

// Engine::DoNextAction, for its whole step: opens `owner`'s stamp; at its end the stamp before it comes back
class Step
{
public:
    explicit Step(void const* owner) : _before(current) { current = Current{owner, NextSerial()}; }
    ~Step() { current = Reopened(_before); }
    Step(Step const&) = delete;
    Step& operator=(Step const&) = delete;

private:
    Current const _before;
};

// Engine::ListenAndExecute, around the action and its listeners: the stamp is closed; at its end an open stamp reopens
// with a new serial (the action may have moved the bot, attacked, killed or changed any value's input)
class Acting
{
public:
    Acting() : _before(current) { current.serial = 0; }
    ~Acting() { current = Reopened(_before); }
    Acting(Acting const&) = delete;
    Acting& operator=(Acting const&) = delete;

private:
    Current const _before;
};
}  // namespace StepStamp

#endif
