/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the goal model (travel plan WT14, WT.21): the scenarios of GoalModelHarness.h on synthetic bots
// and places, each about the chosen goal and its reason, and the planner's route cost on a fixture graph
// (PlannerRouteCostHarness.h, planning WN1a) and candidates on every map (PlannerReachHarness.h, WN1b). The time per
// ranking is printed as information only. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Mgr/Travel tests/goal-model-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include "AssemblyRules.h"
#include "GoalModelHarness.h"
#include "GoalOfferHarness.h"
#include "PlannerReachHarness.h"
#include "PlannerRouteCostHarness.h"

int main()
{
    int passed = 0;
    int failed = 0;
    std::vector<Planner::GoalHarness::Check> checks = Planner::GoalHarness::SyntheticChecks();
    for (Planner::GoalHarness::Check& check : Planner::RouteCostHarness::RouteCostChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::ReachHarness::ReachChecks())
        checks.push_back(std::move(check));
    for (Planner::GoalHarness::Check& check : Planner::GoalHarness::OfferChecks())
        checks.push_back(std::move(check));
    // The model's copy of assembly's roles (GoalModel.h OfferRoleFits) agrees with the manager's (groups and guilds
    // WS12c), every purpose kind has a provider entry, and its Gathering number is the manager's (WS12d)
    bool rolesAgree =
        Planner::Goals::OFFER_SPEC_ROLES == AssemblyRules::SPEC_ROLES &&
        Planner::Goals::OFFER_ROLE_COUNT == AssemblyRules::ROLE_WORDS.size() &&
        Planner::Goals::OFFER_KINDS >= GroupPurposeRules::KIND_WORDS.size() &&
        Planner::Goals::PURPOSE_GATHERING == static_cast<std::uint8_t>(GroupPurposeRules::State::Gathering);
    for (std::uint8_t role = 0; role < Planner::Goals::OFFER_ROLE_COUNT; ++role)
        for (std::uint8_t roles = 0; roles < 16; ++roles)
            rolesAgree = rolesAgree && Planner::Goals::OfferRoleFits(role, roles) ==
                                           AssemblyRules::RolesFit(static_cast<AssemblyRules::Role>(role), roles);
    checks.push_back({"offers: the model's roles agree with assembly's", rolesAgree, ""});
    for (Planner::GoalHarness::Check const& check : checks)
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    std::printf("info: rank over 40 spots and 40 hubs %.1f us\n", Planner::GoalHarness::RankMicroseconds());
    std::printf("goal model selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
