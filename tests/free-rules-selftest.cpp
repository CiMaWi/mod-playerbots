/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Combat foundation CF17d (CF.191, DE 3.4): when a freeing tool's row is due (src/Ai/Base/Table/FreeRules.h). 2.9 s
// and 3.0 s left; a hold without an end; each cost alone due and none not due, at the danger and patient lines; a hold
// that breaks on damage with and without an attacker; a root tool under a stun; a short stun over a long root; a 2 s
// knockdown uses nothing; the costs read only when a hold counts. Exit code 1 on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "FreeRules.h"
#include "SpecTable.h"

using namespace FreeRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

constexpr uint64_t STUN = spec::MechanicMask(spec::Mechanic::Stun);
constexpr uint64_t ROOT = spec::MechanicMask(spec::Mechanic::Root);
constexpr uint64_t FEAR = spec::MechanicMask(spec::Mechanic::Fear);
constexpr uint64_t ROOT_TOOL = spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare);
constexpr uint64_t ALL_TOOL = spec::LOSS_OF_CONTROL_AND_MOVEMENT;

Costs Dangerous()
{
    Costs costs;
    costs.danger = 0.9f;
    return costs;
}

bool DueWith(std::vector<Hold> const& holds, uint64_t frees, bool attacked, Costs const& costs)
{
    return Due(std::span<Hold const>(holds.data(), holds.size()), frees, attacked, [&]() { return costs; });
}

void TimeLeft()
{
    Check(!DueWith({{STUN, 2900, false}}, ALL_TOOL, false, Dangerous()), "2.9 s left: not due");
    Check(DueWith({{STUN, 3000, false}}, ALL_TOOL, false, Dangerous()), "3.0 s left: due");
    Check(DueWith({{STUN, 8000, false}}, ALL_TOOL, false, Dangerous()), "8 s left: due");
    Check(DueWith({{STUN, -1, false}}, ALL_TOOL, false, Dangerous()), "a hold without an end: due");
    Check(!DueWith({{STUN, 2000, false}}, ALL_TOOL, false, Dangerous()), "a 2 s knockdown uses nothing");
    Check(!DueWith({{STUN, 0, false}}, ALL_TOOL, false, Dangerous()), "a hold at its end: not due");
}

void EachCost()
{
    std::vector<Hold> const held = {{STUN, 6000, false}};
    Check(!DueWith(held, ALL_TOOL, false, Costs{}), "a long hold that costs nothing: not due");

    Costs danger;
    danger.danger = 0.4f;
    Check(DueWith(held, ALL_TOOL, false, danger), "own danger 0.4: due");
    danger.danger = 0.39f;
    Check(!DueWith(held, ALL_TOOL, false, danger), "own danger 0.39: not due");

    Costs flight;
    flight.fleeing = true;
    Check(DueWith(held, ALL_TOOL, false, flight), "in a flight: due");

    Costs patient;
    patient.heals = true;
    patient.patientPct = 44.0f;
    Check(DueWith(held, ALL_TOOL, false, patient), "a healer with a member at 44 %: due");
    patient.patientPct = 45.0f;
    Check(!DueWith(held, ALL_TOOL, false, patient), "a healer with a member at the low line: not due");
    patient.patientPct = 100.0f;
    Check(!DueWith(held, ALL_TOOL, false, patient), "a healer with no patient: not due");
    patient.heals = false;
    patient.patientPct = 10.0f;
    Check(!DueWith(held, ALL_TOOL, false, patient), "no healer, a member at 10 %: not due");

    Costs reach;
    reach.melee = true;
    reach.targetInReach = false;
    Check(DueWith(held, ALL_TOOL, false, reach), "a melee bot whose target is out of reach: due");
    reach.targetInReach = true;
    Check(!DueWith(held, ALL_TOOL, false, reach), "a melee bot whose target is in reach: not due");
    reach.melee = false;
    reach.targetInReach = false;
    Check(!DueWith(held, ALL_TOOL, false, reach), "a ranged bot whose target is out of melee reach: not due");
}

void NextHit()
{
    std::vector<Hold> const breaks = {{FEAR, 6000, true}};
    Check(!DueWith(breaks, ALL_TOOL, true, Dangerous()), "breaks on damage, an attacker on the bot: not due");
    Check(DueWith(breaks, ALL_TOOL, false, Dangerous()), "breaks on damage, no attacker: due");
    Check(DueWith({{FEAR, 6000, false}}, ALL_TOOL, true, Dangerous()), "does not break, an attacker: due");
}

void WhatTheToolFrees()
{
    Check(!DueWith({{STUN, 6000, false}}, ROOT_TOOL, false, Dangerous()), "a root tool under a stun: not due");
    Check(DueWith({{STUN, 2000, false}, {ROOT, 8000, false}}, ROOT_TOOL, false, Dangerous()),
          "a short stun over a long root: the root tool due");
    Check(!DueWith({{STUN, 2000, false}, {ROOT, 8000, false}}, STUN, false, Dangerous()),
          "a short stun over a long root: a stun-only tool not due");
    Check(DueWith({{ROOT, 1000, false}, {STUN, 5000, false}}, ALL_TOOL, false, Dangerous()),
          "a later hold that counts makes the row due");
    Check(!DueWith({}, ALL_TOOL, false, Dangerous()), "no hold: not due");
}

void CostsReadLazily()
{
    int asked = 0;
    auto const read = [&]()
    {
        ++asked;
        return Dangerous();
    };
    std::vector<Hold> const shortHold = {{STUN, 1000, false}};
    Due(std::span<Hold const>(shortHold.data(), shortHold.size()), ALL_TOOL, false, read);
    Check(asked == 0, "a hold that does not count: the costs are not read");
    std::vector<Hold> const longHolds = {{STUN, 5000, false}, {ROOT, 5000, false}};
    Due(std::span<Hold const>(longHolds.data(), longHolds.size()), ALL_TOOL, false, read);
    Check(asked == 1, "two holds that count: the costs are read once");
}
}  // namespace

int main()
{
    TimeLeft();
    EachCost();
    NextHit();
    WhatTheToolFrees();
    CostsReadLazily();
    std::cout << "free-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
