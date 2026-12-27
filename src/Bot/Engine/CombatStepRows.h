/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATSTEPROWS_H
#define _PLAYERBOT_COMBATSTEPROWS_H

#include <chrono>
#include <cstddef>
#include <optional>

#include "PerfMonitor.h"
#include "StallLog.h"

// What a step of the combat engine pays (CN45a), as monitor rows. Counters only: nothing here changes what a bot
// decides, and with the PerfMonitor off no clock is read.
//  - `Engine tick: combat`: the combat engine's steps, a part of `Engine tick`. A stall scope, as it holds other rows:
//    as an operation it would name every stall in it;
//  - `Combat step: rows below press`: per step that pressed an action, the check and the push of every trigger whose
//    first handler ranks under it; `... count` holds how many were checked (the count is the row's time field). An
//    upper bound of what a walk that stops at the press saves: a later row may read a value a skipped one computed;
//  - `Combat step: isUseful`, `Combat step: isPossible`: the engine loop's questions to its candidates;
//  - `Combat step: aura by name`, `Aura by name`: PlayerbotAI::HasAura and GetAura by name, inside a combat step and
//    everywhere else.
namespace CombatStepRows
{
using Clock = std::chrono::steady_clock;

// Placed in Engine::DoNextAction for the whole step. A step run inside a step leaves the outer one's rows whole
class Step
{
public:
    explicit Step(bool combat);
    ~Step();

    Step(Step const&) = delete;
    Step& operator=(Step const&) = delete;

    // The step ended with this action; rank: its basket's relevance before the multipliers
    void Pressed(float rank);

private:
    bool const _on;
    bool const _outer;
    std::size_t const _first;
    std::optional<StallScope> _scope;  // empty unless measured
};

// One trigger's check, or its push, in a measured combat step
class TableRow
{
public:
    TableRow(float relevance, bool check);
    ~TableRow();

    TableRow(TableRow const&) = delete;
    TableRow& operator=(TableRow const&) = delete;

private:
    bool const _on;
    bool const _check;
    float const _relevance;
    Clock::time_point _started;
};

// The row of a question the loop asks; null outside a measured combat step
PerformanceData* UsefulRow();
PerformanceData* PossibleRow();
// The row of an aura look-up by name; null with the monitor off
PerformanceData* AuraRow();
}  // namespace CombatStepRows

#endif
