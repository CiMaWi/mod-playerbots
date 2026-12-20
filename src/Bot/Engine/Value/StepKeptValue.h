/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEPKEPTVALUE_H
#define PLAYERBOTS_STEPKEPTVALUE_H

#include <cstdint>
#include <ctime>
#include <string>

#include "StepStamp.h"
#include "Timer.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

namespace StepStamp
{
// The test constraint value_shadow on the bot (Value.cpp)
bool Shadowed(PlayerbotAI* botAI);
// value_shadow: the line of a kept result that differs from the fresh one, as a `[Route] <bot>` line the scenario
// runner reads: `[ValueShadow] <value name> differs: kept <...> fresh <...>` (Value.cpp)
void NoteDiffers(PlayerbotAI* botAI, std::string const& name, std::string const& kept, std::string const& fresh);
// A result in the line: a list as its guids, a unit as its guid or `none`
std::string Describe(GuidVector const& guids);
std::string Describe(Unit* unit);

inline Moment Now(PlayerbotAI const* botAI)
{
    return Moment{Of(botAI), getMSTime(), static_cast<std::int64_t>(time(nullptr))};
}
}  // namespace StepStamp

// Logic cost LG6 (LG.10): a value computed at every read (check interval 1) that keeps its result while the step
// stamp stands (StepStamp.h): its reads in one engine step, between two actions, compute it once. Set and Reset drop
// the kept result. Under the test constraint value_shadow the value computes at every read as before and the bot uses
// that fresh result; a read the keep would have answered compares the two and writes the line when they differ
template <class T, class Base>
class StepKeptValue : public Base
{
public:
    using Base::Base;

    T Get() override { return Read(); }
    T& RefGet() override { return Read(); }
    void Set(T val) override
    {
        _keeper.Drop();
        Base::Set(val);
    }
    void Reset() override
    {
        _keeper.Drop();
        Base::Reset();
    }

private:
    T& Read()
    {
        if (this->checkInterval >= 2)
            return Base::RefGet();

        StepStamp::ReadKind const kind = _keeper.Read(
            this->value, StepStamp::Now(this->botAI), StepStamp::Shadowed(this->botAI),
            [this]()
            {
                PerfMonitorScope scope(this->GetPerfData());
                return this->Calculate();
            },
            [this](T const& kept, T const& fresh)
            {
                StepStamp::NoteDiffers(this->botAI, this->getName(), StepStamp::Describe(kept),
                                       StepStamp::Describe(fresh));
            });
        // Count rows (PerfMonitor on): the reads the keep answered, and under value_shadow the reads it would have
        // answered (each compared; a difference writes its line)
        if (kind != StepStamp::ReadKind::Computed && PerfMonitor::IsEnabled())
        {
            PerformanceData*& row = kind == StepStamp::ReadKind::Kept ? _keptRow : _comparedRow;
            if (!row)
                row = sPerfMonitor.acquire(
                    PERF_MON_TOTAL,
                    (kind == StepStamp::ReadKind::Kept ? "Value kept: " : "Value shadow compared: ") + this->getName());
            PerfMonitor::CountCall(row);
        }
        return this->value;
    }

    StepStamp::Keeper<T> _keeper;
    PerformanceData* _keptRow = nullptr;
    PerformanceData* _comparedRow = nullptr;
};

#endif
