/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP targets VG24 and VG25: what an enemy's totem is worth (src/Ai/Base/Table/TotemRules.h) and what an enemy's pet is
// worth to a control (src/Ai/Base/Table/EnemyPetRules.h). Exit code 1 on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>

#include "EnemyPetRules.h"
#include "TotemRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAILED: " << what << "\n";
}

void Totems()
{
    using namespace TotemRules;
    constexpr std::array<std::uint32_t, 15> SPELLS{16190, 30706, 8177, 8143, 2484, 8170, 8512, 8075,
                                                   3738,  8227,  5394, 8190, 5675, 3599, 5730};
    // A side with more in it never makes a totem worth less
    for (std::uint32_t const spell : SPELLS)
        for (std::uint32_t mask = 0; mask < 64; ++mask)
            for (std::uint32_t bit = 0; bit < 6; ++bit)
            {
                auto const sides = [](std::uint32_t m)
                { return Sides{(m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0, (m & 16) != 0, (m & 32) != 0}; };
                Check(WorthOf(spell, sides(mask), 20.0f) <= WorthOf(spell, sides(mask | (1u << bit)), 20.0f),
                      "a side with more in it: totem " + std::to_string(spell));
            }

    Sides none;
    Sides fear;
    fear.ownFear = true;
    Check(WorthOf(8143, none, 5.0f) == Worth::None && WorthOf(8143, fear, 5.0f) == Worth::Much,
          "a totem against fear counts for a side that uses it");
    Check(WorthOf(8190, none, NEAR_YD) == Worth::Little && WorthOf(8190, none, NEAR_YD - 0.1f) == Worth::Some,
          "a burning totem counts more near the bot");
    Check(WorthOf(1, fear, 5.0f) == Worth::None && WorthOf(0, fear, 5.0f) == Worth::None, "an unknown one is left");

    Check(Spare(false, false, 0.0f, true) && Spare(true, false, 1.0f, true), "no target, or one out of sight: spare");
    Check(!Spare(true, true, MELEE_REACH_YD - 0.1f, true) && Spare(true, true, MELEE_REACH_YD, true),
          "a melee bot is busy with a target in its reach");
    Check(!Spare(true, true, RANGED_REACH_YD - 0.1f, false) && Spare(true, true, RANGED_REACH_YD, false),
          "a ranged bot with one in its range");
}

void Pets()
{
    using namespace EnemyPetRules;
    for (std::uint8_t kind = 0; kind <= static_cast<std::uint8_t>(Kind::Ghoul); ++kind)
    {
        Facts facts{static_cast<Kind>(kind), 1.0f, false, true};
        Check(ControlWorth(facts) >= 0.0f && ControlWorth(facts) < 1.0f, "a pet is worth less than any caster");
        facts.attacked = true;
        Check(ControlWorth(facts) == 0.0f, "none that is attacked");
        facts.attacked = facts.fights = false;
        Check(ControlWorth(facts) == 0.0f, "none that does nothing");
    }
    Check(DiesSoon({Kind::Hunter, 0.3f, true, true}) && !DiesSoon({Kind::Hunter, 0.3f, false, true}) &&
              !DiesSoon({Kind::Hunter, 0.5f, true, true}),
          "it dies soon: low and attacked");
    Check(KindOf(417, false) == Kind::Felhunter && KindOf(12345, true) == Kind::Hunter &&
              KindOf(12345, false) == Kind::Other,
          "kinds by entry and owner");
}
}  // namespace

int main()
{
    Totems();
    Pets();
    std::cout << "totem-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
