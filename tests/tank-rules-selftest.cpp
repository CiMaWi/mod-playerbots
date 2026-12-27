/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of who is a tank by his build (src/Bot/Factory/TankRules.h, dungeons-4 WJ23a): for every class, tab,
// form, presence and PlaysCat a bot's answer is the one AiFactory gives the tank strategy by, and a player's form or
// presence still counts.
#include <iostream>
#include <string>

#include "TankRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

// AiFactory::AddDefaultCombatStrategies, the branches that give a tank strategy: the protection tabs of warrior and
// paladin, the death knight's blood tab, and the feral tab of a druid that does not play cat
bool FactoryTank(int cls, int tab, bool playsCat)
{
    return (cls == 1 && tab == 2) || (cls == 2 && tab == 1) || (cls == 6 && tab == 0) ||
           (cls == 11 && tab == 1 && !playsCat);
}
}  // namespace

int main()
{
    for (int cls = 1; cls <= 11; ++cls)
    {
        for (int tab = 0; tab < 3; ++tab)
        {
            for (int flags = 0; flags < 8; ++flags)
            {
                bool const bearForm = flags & 1;
                bool const frost = flags & 2;
                bool const playsCat = flags & 4;
                std::string const name =
                    "class " + std::to_string(cls) + " tab " + std::to_string(tab) + " flags " + std::to_string(flags);

                bool const bot = TankRules::TankByBuild({cls, tab, bearForm, frost, playsCat, true});
                Check(bot == FactoryTank(cls, tab, playsCat), "bot: " + name);

                bool const player = TankRules::TankByBuild({cls, tab, bearForm, frost, playsCat, false});
                bool const stands = (cls == 6 && frost) || (cls == 11 && tab == 1 && bearForm);
                Check(player == (FactoryTank(cls, tab, playsCat) || stands), "player: " + name);
            }
        }
    }

    // A cat druid in bear form and a death knight in Frost Presence without the blood tab: a bot is no tank
    Check(!TankRules::TankByBuild({11, 1, true, false, true, true}), "a cat bot in bear form");
    Check(!TankRules::TankByBuild({6, 1, false, true, false, true}), "a frost bot in Frost Presence");

    std::cout << "tank-rules: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
