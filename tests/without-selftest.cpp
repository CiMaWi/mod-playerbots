/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the rules left out per side (PvP test bench VT17; Without.h): the text form, the refusals, the
// canonical text and the two questions the engine and the cast gate ask. Action names and ids are a list of this test;
// the model bot has the two members Without reads of PlayerbotAI.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Tactics /I src/Ai/World/Rpg /I src/Bot/Engine
//   tests/without-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "Without.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

std::string const ACTIONS[] = {"kick", "pvp trinket", "frost nova"};

std::uint32_t IdOf(std::string const& name)
{
    for (std::uint32_t index = 0; index < std::size(ACTIONS); ++index)
        if (ACTIONS[index] == name)
            return index + 1;
    return 0;
}

bool Read(std::string const& text, Without::Set& set, std::string& error)
{
    return Without::Parse(text, [](std::string const& name) { return IdOf(name) != 0; }, IdOf, set, error);
}

struct Bot
{
    TestConstraints::Set testConstraints{0};
    std::shared_ptr<Without::Set const> testWithout;
};

struct Node
{
    std::uint32_t id;
    mutable int asked{0};
    std::uint32_t getId() const
    {
        ++asked;
        return id;
    }
};
}  // namespace

int main()
{
    Without::Set set;
    std::string error;

    Check(Read("none", set, error) && set.Empty() && set.text.empty(), "none is the empty set");
    Check(Read("Kick+kind:interrupt+pvp_trinket", set, error) && set.kinds == CombatKinds::INTERRUPT &&
              set.ids == std::vector<std::uint32_t>({1, 2}) && set.text == "kick+kind:interrupt+pvp_trinket",
          "names and kinds, case folded, a space as _");
    Check(Read("frost nova", set, error) && set.text == "frost_nova", "a space is written back as _");
    Check(Read("kind:dispel+kind:cc", set, error) && (set.kinds & CombatKinds::PURGE) &&
              (set.kinds & CombatKinds::CONTROL) && !(set.kinds & CombatKinds::HEAL),
          "dispel takes every dispel type, the purge and the steal");
    Check(!Read("kik", set, error) && error.find("unknown action 'kik'") != std::string::npos && set.Empty(),
          "an unknown action is refused");
    Check(!Read("kind:stun", set, error) && error.find("unknown kind 'stun'") != std::string::npos &&
              error.find("interrupt") != std::string::npos,
          "an unknown kind is refused and the kinds are named");
    Check(!Read("kick+kick", set, error) && !Read("kind:heal+kind:heal", set, error), "an entry twice is refused");
    Check(!Read("", set, error) && !Read("kick+", set, error), "an empty entry is refused");
    Check(Without::BreakerSpell(42292) && !Without::BreakerSpell(1766), "the control breakers");

    Read("kick+kind:interrupt", set, error);
    Bot bot;
    bot.testWithout = std::make_shared<Without::Set const>(set);
    Node kick{1};
    Node nova{3};
    Check(!Without::LeavesAction(&bot, kick) && !Without::Kinds(&bot) && !kick.asked,
          "without the row tactics nothing is left out and no id is asked");
    bot.testConstraints = TestConstraints::TACTICS;
    Check(Without::LeavesAction(&bot, kick) && !Without::LeavesAction(&bot, nova) &&
              Without::Kinds(&bot) == CombatKinds::INTERRUPT,
          "under the row the named action and the kind are left out, others not");
    bot.testWithout.reset();
    Check(!Without::LeavesAction(&bot, kick) && !Without::Kinds(&bot), "without a set nothing is left out");

    std::printf("without: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
