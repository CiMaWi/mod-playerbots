/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEPKEPTVALUE_H
#define PLAYERBOTS_STEPKEPTVALUE_H

#include <cstdint>
#include <ctime>

#include "StepStamp.h"
#include "Timer.h"
#include "Value.h"

class PlayerbotAI;

namespace StepStamp
{
inline Moment Now(PlayerbotAI const* botAI)
{
    return Moment{Of(botAI), getMSTime(), static_cast<std::int64_t>(GetEpochTime().count())};
}
}  // namespace StepStamp

// Logic cost LG6 (LG.10): a value computed at every read (check interval 1) that keeps its result while the step
// stamp stands (StepStamp.h): its reads in one engine step, between two actions, compute it once. Set and Reset drop
// the kept result (its exactness was proven by a shadow compare, 0 differences, removed at planner-4's landing PWL1)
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

        StepStamp::ReadKind const kind = _keeper.Read(this->value, StepStamp::Now(this->botAI),
                                                      [this]()
                                                      {
                                                          PerfMonitorScope scope(this->GetPerfData());
                                                          return this->Calculate();
                                                      });
        // Count row (PerfMonitor on): the reads the keep answered
        if (kind == StepStamp::ReadKind::Kept && PerfMonitor::IsEnabled())
        {
            if (!_keptRow)
                _keptRow = sPerfMonitor.acquire(PERF_MON_TOTAL, "Value kept: " + this->getName());
            PerfMonitor::CountCall(_keptRow);
        }
        return this->value;
    }

    StepStamp::Keeper<T> _keeper;
    PerformanceData* _keptRow = nullptr;
};

#endif
