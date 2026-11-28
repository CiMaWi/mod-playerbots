/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERPOOLTYPES_H
#define _PLAYERBOT_PLANNERPOOLTYPES_H

// The planner pool's plain types (PlannerPool.h): its limits, a job and its result, the recheck before a result is
// used and the pool's counters. Without the pool itself, so PlannerService.h's includers do not compile it

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <variant>

#include "PlannerSnapshot.h"

namespace Planner
{
constexpr std::size_t TIMING_SAMPLES = 1024;  // recent jobs behind the p50/p95
constexpr std::uint32_t THREADS_MAX = 16;
constexpr std::size_t EXPIRED_MAX = 4096;         // bots whose expired result is remembered for ForgetExpired
constexpr std::uint32_t RESULT_KEEP_MS = 120000;  // a result nobody took in this time expires
constexpr std::uint32_t SWEEP_MS = 1000;

enum class JobKind : std::uint8_t
{
    Goals,  // the ranked goals with their circuit (WT14, GoalModel.h); PlannerService applies them (WT16)
};

namespace Goals
{
struct GoalPlan;  // GoalModel.h
}
}  // namespace Planner

namespace SkillPath
{
struct Path;  // SkillPathTypes.h
}

namespace Materials
{
struct Rates;  // MaterialRules.h
}

namespace Planner
{
struct GoalsAnswer
{
    std::shared_ptr<Goals::GoalPlan const> plan;
    std::shared_ptr<SkillPath::Path const> path;  // the bot's skill path, computed with the plan (WR11); null: none
    // The rates the gather rules weighed the plan's circuit at (professions WR13c: the pass-by gate reads them)
    std::shared_ptr<Materials::Rates const> gatherRates;
};

using Payload = std::variant<std::monostate, GoalsAnswer>;
// A pure function of the snapshot. None or an exception = failed: the bot gets no result and keeps today's pick
using Compute = std::function<std::optional<Payload>(Snapshot const&)>;

struct Job
{
    JobKind kind{JobKind::Goals};
    Snapshot snapshot;
    Compute compute;
};

struct Result
{
    std::uint64_t bot{0};
    std::uint32_t stateVersion{0};  // the snapshot's, for the recheck
    std::uint32_t takenMs{0};       // the snapshot's time: the plan's (GoalApply::TakePlan)
    JobKind kind{JobKind::Goals};
    Payload payload;
    std::uint32_t computeNs{0};
    std::uint32_t waitNs{0};
};

enum class Verdict : std::uint8_t
{
    Use,
    Dead,
    Version,
};
constexpr std::size_t VERDICT_COUNT = 3;

struct CurrentState
{
    bool alive{true};
    std::uint32_t stateVersion{0};
};

// The bot's map thread, before a result is used. A result is refused only when it answers another situation than the
// bot's: the bot is dead, or its level, zone, life or group changed since the snapshot (the state version), which asks
// for the next plan at once. Its age and the way the bot has walked since refuse nothing: a late plan beats none
// (the 5000-bot night lab5-20261128-111748: with the pool full every plan came after the age limit or to a bot that
// had wandered off, each bot asked again, and nobody quested)
inline Verdict Recheck(Result const& result, CurrentState const& now)
{
    if (!now.alive)
        return Verdict::Dead;
    if (now.stateVersion != result.stateVersion)
        return Verdict::Version;
    return Verdict::Use;
}

struct PoolStats
{
    std::uint32_t threads{0};
    std::uint64_t submitted{0};   // accepted by Submit
    std::uint64_t replaced{0};    // a waiting job superseded by the same bot's newer one
    std::uint64_t dropped{0};     // the jobs waiting at Stop
    std::uint64_t run{0};         // jobs a worker ran
    std::uint64_t failures{0};    // jobs that returned none or threw
    std::uint64_t made{0};        // results of the jobs that did not fail
    std::uint64_t taken{0};       // results taken by their bot
    std::uint64_t expired{0};     // results nobody took within the keep time
    std::uint64_t superseded{0};  // results not kept or replaced: the bot's later job was waiting or done
    std::uint64_t posted{0};      // Post()ed tasks
    std::uint64_t tasksRun{0};
    std::uint64_t taskFailures{0};
    std::uint64_t tasksDropped{0};                        // waiting at Stop
    std::array<std::uint64_t, VERDICT_COUNT> verdicts{};  // the bots' rechecks of taken results, by Verdict
    std::uint32_t waiting{0};
    std::uint32_t peakWaiting{0};
    std::uint32_t results{0};  // made, not yet taken or expired
    // Nanoseconds: a no-op job takes well under a microsecond
    std::uint32_t computeP50Ns{0};
    std::uint32_t computeP95Ns{0};
    std::uint32_t waitP50Ns{0};
    std::uint32_t waitP95Ns{0};
    std::uint64_t computeNs{0};  // all jobs' compute time: mean = computeNs / run
    std::uint64_t busyNs{0};     // all workers' time in jobs and tasks: busy share = busyNs / (threads x uptimeNs)
    std::uint64_t uptimeNs{0};   // since Start
};
}  // namespace Planner

#endif
