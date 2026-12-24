/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of a flight's own spells (src/Ai/World/Pvp/FlightToolRules.h, world PvP): which tool fits a bot on the run,
// and the order of a class's tools.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Pvp tests/flight-tool-rules-selftest.cpp

#include <cstdio>
#include <string_view>

#include "FlightToolRules.h"

namespace
{
using namespace FlightToolRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAIL %s\n", what);
}

constexpr std::uint8_t PALADIN = 2, ROGUE = 4, SHAMAN = 7, MAGE = 8, DRUID = 11, WARRIOR = 1;

Runner On(std::uint8_t playerClass, float yards = 5.0f)
{
    Runner runner{};
    runner.playerClass = playerClass;
    runner.yards = yards;
    runner.moves = true;
    runner.underSky = true;
    return runner;
}

std::string_view First(Runner const& runner)
{
    int const next = Next(runner, 0);
    return next == NONE ? "none" : TOOLS[next].spell;
}

void TestClasses()
{
    Runner rogue = On(ROGUE);
    Check(First(rogue) == "vanish", "a rogue hides first");
    int const second = Next(rogue, static_cast<std::size_t>(Next(rogue, 0)) + 1);
    Check(second != NONE && std::string_view(TOOLS[second].spell) == "sprint", "else it sprints");
    rogue.faster = true;
    Check(Next(rogue, static_cast<std::size_t>(Next(rogue, 0)) + 1) == NONE, "no second tool for speed");

    Runner mage = On(MAGE);
    Check(First(mage) == "blink", "a mage on the run leaps");
    mage.moves = false;
    Check(First(mage) == "none", "not while it stands: the leap would go anywhere");

    Runner paladin = On(PALADIN);
    Check(First(paladin) == "none", "nothing holds the paladin's feet");
    paladin.slowed = true;
    Check(First(paladin) == "hand of freedom", "it frees its feet");

    Runner druid = On(DRUID);
    Check(First(druid) == "travel form", "a druid changes its form");
    druid.cat = true;
    Check(First(druid) == "dash", "a cat dashes");
    druid.cat = false;
    druid.underSky = false;
    Check(First(druid) == "none", "no travel form under a roof");

    Runner shaman = On(SHAMAN);
    Check(First(shaman) == "ghost wolf", "a shaman runs as a wolf");
    shaman.faster = true;
    Check(First(shaman) == "none", "it is one already");
    Check(First(On(WARRIOR)) == "none", "a warrior has none");
}

void TestDistance()
{
    Check(First(On(ROGUE, 30.0f)) == "vanish" && First(On(ROGUE, 45.0f)) == "none", "a far pursuer costs no tool");
    Check(First(On(DRUID, 45.0f)) == "travel form", "a form costs no cooldown and serves farther off");
}

// What a bot counts on before it runs (FlightTools::Ready): neither the run nor a snare is there yet
void TestServes()
{
    for (Tool const& tool : TOOLS)
    {
        Runner still = On(tool.playerClass);
        still.moves = false;
        still.cat = true;
        Check(Serves(tool, still), tool.spell);
    }
}
}  // namespace

int main()
{
    TestClasses();
    TestDistance();
    TestServes();
    std::printf("flight-tool-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
