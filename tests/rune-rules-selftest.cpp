/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the rune rules (src/Ai/World/Rpg/RuneRules.h, class combat 2 KD4b, DECISIONS KD.8): the rune of
// each weapon over the levels 55 to 80 against the decision's table written out here, both roles, a two-hander, a
// one-hander and a second weapon; and when a worn weapon still needs its rune.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>

#include "RuneRules.h"

namespace
{
int checks = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (!ok)
    {
        ++failed;
        std::cout << "FAIL: " << what << '\n';
    }
}

struct Taught
{
    std::uint32_t spell;
    std::uint32_t level;  // trainer_spell, trainer 13
    int hands;            // the weapon it takes: 0 any, 1 one-handed, 2 two-handed
};
constexpr std::array<Taught, 10> TRAINER{{{53341, 55, 0},
                                          {53343, 55, 0},
                                          {53342, 57, 2},
                                          {54447, 57, 1},
                                          {53331, 60, 0},
                                          {53323, 63, 2},
                                          {54446, 63, 1},
                                          {53344, 70, 0},
                                          {62158, 72, 2},
                                          {70164, 72, 1}}};

auto UsableAt(std::uint32_t level, bool twoHanded)
{
    return [level, twoHanded](std::uint32_t spell)
    {
        for (Taught const& rune : TRAINER)
            if (rune.spell == spell)
                return level >= rune.level && (!rune.hands || (rune.hands == 2) == twoHanded);
        return false;
    };
}

// KD.8, written out
std::uint32_t Decided(bool tank, bool twoHanded, bool offHand, std::uint32_t level)
{
    if (tank && level >= 72)
        return twoHanded ? 62158 : 70164;
    if (tank && level >= 63)
        return twoHanded ? 53323 : 54446;
    if (offHand)
        return 53343;
    return level >= 70 ? 53344 : 53341;
}
}  // namespace

int main()
{
    using namespace RuneRules;
    for (std::uint32_t level = 55; level <= 80; ++level)
        for (bool const tank : {false, true})
            for (Weapon const weapon : {Weapon{true, false}, Weapon{false, false}, Weapon{false, true}})
            {
                auto const usable = UsableAt(level, weapon.twoHanded);
                std::uint32_t const want = Decided(tank, weapon.twoHanded, weapon.offHand, level);
                std::uint32_t const best = Best(tank, weapon, usable);
                std::string const what = std::to_string(level) + (tank ? " tank" : " damage") +
                                         (weapon.twoHanded ? " two-hander"
                                          : weapon.offHand ? " second weapon"
                                                           : " one-hander");
                Check(best == want && IsRune(best), what + ": " + std::to_string(best));
                auto const wearing = [&](std::uint32_t enchanted)
                {
                    return Missing(tank, weapon, usable,
                                   [enchanted](std::uint32_t spell) { return spell == enchanted; });
                };
                Check(wearing(0) == want, what + ": bare");
                Check(wearing(want) == 0, what + ": the right rune needs no trip");
                Check(wearing(53331) == want, what + ": another rune is replaced");
            }

    auto const none = [](std::uint32_t) { return false; };
    Check(!Best(false, {true, false}, none) && !Missing(true, {}, none, none), "no rune known: none");
    Check(!Missing(false, {true, false}, UsableAt(60, true), [](std::uint32_t spell) { return spell == 53344; }),
          "a better rune of the line than the best known stays");
    Check(!IsRune(0) && !IsRune(53331) && !IsRune(53342) && !IsRune(54447), "the runes left out are none of ours");

    std::cout << "RUNE rules selftest: " << checks << " checks, " << failed << " failed (" << (failed ? "FAIL" : "PASS")
              << ")\n";
    return failed ? 1 : 0;
}
