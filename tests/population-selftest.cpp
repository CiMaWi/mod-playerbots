/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the population rules (src/Bot/PopulationPolicy.h): the rotation schedule, the retirement of
// surplus bots, the roster's count change (".playerbots population resize"), the startup factory's refill, the
// roster in memory (src/Bot/PopulationRoster.h), the logout rule, the level-1 stream (GP12) and its replacement at the
// ceiling (GP13d), each selftest printing
// its own check count, then the creation fixture's plans 2000 -> 2050 -> 1950 as the console logs them and the
// stream's share table (GP.30). "--full" runs the longer rotation, retirement and stream simulations; "--seed N"
// starts the stream's random runs at N (default 1).
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "PopulationPolicySim.h"

int main(int argc, char** argv)
{
    bool full = false;
    uint32_t seed = 1;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--full") == 0)
            full = true;
        else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc)
            seed = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));

    std::vector<std::string> failures;
    uint32_t const rotation = PopulationPolicy::RotationSelftest(failures, full);
    uint32_t const retire = PopulationPolicy::RetireSelftest(failures, full);
    uint32_t const resize = PopulationPolicy::ResizeSelftest(failures);
    uint32_t const refill = PopulationPolicy::RefillSelftest(failures);
    uint32_t const roster = PopulationPolicy::RosterSelftest(failures);
    uint32_t const logout = PopulationPolicy::LogoutSelftest(failures);
    uint32_t const stream = PopulationPolicy::StreamSelftest(failures, full, seed);
    uint32_t const replace = PopulationPolicy::ReplaceSelftest(failures, full, seed);
    uint32_t const checks = rotation + retire + resize + refill + roster + logout + stream + replace;
    for (std::string const& failure : failures)
        std::cout << "FAIL " << failure << "\n";

    std::cout << "rotation: " << rotation << " checks\n";
    std::cout << "retire: " << retire << " checks\n";
    std::cout << "resize: " << resize << " checks\n";
    std::cout << "refill: " << refill << " checks\n";
    std::cout << "logout: " << logout << " checks\n";
    std::cout << "stream: " << stream << " checks, random runs from seed " << seed << "\n";
    std::cout << "replace: " << replace << " checks\n";

    std::vector<PopulationPolicy::ResizeRange> grow = PopulationPolicy::ResizeCreationFixture();
    PopulationPolicy::ResizePlan(grow, 2050);
    std::cout << "plan 2000 -> 2050: " << PopulationPolicy::ResizePlanText(grow) << "\n";
    std::vector<PopulationPolicy::ResizeRange> shrink = PopulationPolicy::ResizeApply(grow);
    PopulationPolicy::ResizePlan(shrink, 1950);
    std::cout << "plan 2050 -> 1950: " << PopulationPolicy::ResizePlanText(shrink) << "\n";
    std::cout << "stream shares, % of the team, then of the race:\n";
    for (std::string const& line :
         PopulationPolicy::StreamShareText(PopulationPolicy::StreamShares(PopulationPolicy::StreamWotlkPairs())))
        std::cout << line << "\n";

    std::cout << "population selftest: " << checks << " checks, " << failures.size() << " failures"
              << (failures.empty() ? " (PASS)" : "") << "\n";
    return failures.empty() ? 0 : 1;
}
