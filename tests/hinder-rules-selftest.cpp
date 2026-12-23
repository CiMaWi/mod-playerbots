/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the tool a fleeing bot presses at its pursuer (src/Ai/World/Pvp/HinderRules.h, open-world fights VW16):
// which hold helps against whom, the reach, a tool that is not ready, how a pursuer hurts and when a
// flight asks; what brings a fighter at hand to one who keeps away (VW14).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Pvp tests/hinder-rules-selftest.cpp

#include <cstdio>
#include <string_view>

#include "HinderRules.h"

namespace
{
using namespace HinderRules;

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
    std::printf("FAIL: %s\n", what);
}

std::string_view Name(int tool) { return tool == NONE ? "none" : TOOLS[static_cast<std::size_t>(tool)].spell; }

Foe At(Pursuer pursuer, float yards, bool slowed = false, bool ailing = false)
{
    return Foe{pursuer, yards, slowed, ailing};
}

void Tools()
{
    int const nova = Best(8, At(Pursuer::Contact, 3.0f), 0);
    Check(Name(nova) == "frost nova", "a mage roots who stands on it");
    int const breath = Best(8, At(Pursuer::Contact, 3.0f), 1u << nova);
    Check(Name(breath) == "dragon's breath", "or dazes him when it is not ready");
    std::uint32_t const spent = 1u << nova | 1u << breath;
    Check(Name(Best(8, At(Pursuer::Contact, 3.0f), spent)) == "cone of cold", "or slows him");
    Check(Best(8, At(Pursuer::Contact, 3.0f, true), spent) == NONE, "but not one who is slowed");
    Check(Best(8, At(Pursuer::Shooter, 3.0f), spent) == NONE, "against a shooter no slow helps");
    int const pet = Best(3, At(Pursuer::Contact, 20.0f), 0);
    Check(Name(pet) == "intimidation", "a hunter's pet stuns who runs up");
    Check(Name(Best(3, At(Pursuer::Contact, 20.0f), 1u << pet)) == "concussive shot", "or a shot slows him");
    Check(Name(Best(3, At(Pursuer::Contact, 3.0f), 0)) == "scatter shot", "who stands on it is dazed");
    Check(Name(Best(3, At(Pursuer::Contact, 3.0f, false, true), 1u << pet)) == "wing clip",
          "not with its poison on him, and no shot at arm's length");
    Check(Name(Best(6, At(Pursuer::Caster, 25.0f), 0)) == "strangulate", "a caster is silenced");
    Check(Best(6, At(Pursuer::Shooter, 25.0f), 0) == NONE, "a shooter is not");
    Check(Name(Best(5, At(Pursuer::Shooter, 6.0f), 0)) == "psychic scream", "a fear helps against all");
    Check(Best(5, At(Pursuer::Contact, 9.0f), 0) == NONE, "not beyond its reach");
    Check(Best(1, At(Pursuer::Contact, 3.0f), ~0u) == NONE, "none when all were tried");
    Check(Best(10, At(Pursuer::Contact, 3.0f), 0) == NONE, "no such class");
}

void Pursuers()
{
    Check(PursuerOf(1, false, false) == Pursuer::Contact && PursuerOf(3, false, false) == Pursuer::Shooter &&
              PursuerOf(8, false, false) == Pursuer::Caster,
          "by the class");
    Check(PursuerOf(11, true, false) == Pursuer::Contact && PursuerOf(11, false, false) == Pursuer::Caster,
          "a druid by its form");
    Check(PursuerOf(7, false, true) == Pursuer::Caster && PursuerOf(7, false, false) == Pursuer::Contact,
          "a shaman by its cast");
}

void Moments()
{
    Check(Asks(0, 0, 0, 30.0f) && !Asks(PRESS_MS, 0, 0, 30.0f), "the start lasts 1.5 s, whatever the distance");
    Check(Asks(9000, 0, 0, 10.0f), "later one who is on the bot is worth the first tool");
    Check(!Asks(1000, 1, 900, 3.0f) && Asks(5000, 1, AGAIN_MS, 3.0f), "a while between two");
    Check(!Asks(9000, 1, 8000, 10.5f), "no second one at a distance");
    Check(!Asks(20000, PRESSES, 9000, 3.0f), "three in a flight");
}

// The first closer that fits, as KeepAtHandAction goes through them; `spent`: a bit per one that is not ready
std::string_view Closes(std::uint8_t playerClass, float yards, bool slowed, bool rested, std::uint32_t spent = 0)
{
    for (std::size_t index = 0; index < CLOSERS.size(); ++index)
        if (!(spent & 1u << index) && Fits(CLOSERS[index], playerClass, yards, slowed, rested))
            return CLOSERS[index].spell;
    return "none";
}

void Closers()
{
    Check(Closes(6, 20.0f, false, true) == "death grip", "a death knight pulls who is away");
    Check(Closes(6, 20.0f, true, false) == "death grip", "slowed or not, and whatever was pressed last");
    Check(Closes(6, 20.0f, false, true, 1u << 1) == "chains of ice", "or slows him when it cannot");
    Check(Closes(6, 3.0f, false, true) == "chains of ice", "no pull at hand");
    Check(Closes(6, 3.0f, true, true) == "none", "no slow on one who is slowed");
    Check(Closes(6, 3.0f, false, false) == "none", "a while between two slows");
    Check(Closes(4, 7.9f, false, true) == "none" && Closes(4, 8.0f, false, true) == "shadowstep",
          "a jump only from out of reach");
    Check(Closes(1, 3.0f, false, true) == "hamstring" && Closes(1, 8.0f, false, true) == "piercing howl" &&
              Closes(1, 12.0f, false, true) == "none",
          "a warrior's slows by their reach");
    Check(Closes(8, 3.0f, false, true) == "none", "a class without a row has none");
}
}  // namespace

int main()
{
    Tools();
    Pursuers();
    Moments();
    Closers();
    std::printf("hinder-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
