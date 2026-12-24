/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RUNERULES_H
#define _PLAYERBOT_RUNERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <vector>

// Which rune a death knight puts on a weapon at a runeforge, and where the rune's stop goes on an errand trip (class
// combat 2 KD4b, DECISIONS KD.8). Pure and free of core types, so tests/rune-rules-selftest.cpp runs the code the
// server runs; EnchantPieces.cpp fills it from the bot. Not used: Lichbane and the two runes against spells
namespace RuneRules
{
// The spells the class trainers teach; the level is trainer_spell's
constexpr std::uint32_t CINDERGLACIER = 53341;       // 55
constexpr std::uint32_t RAZORICE = 53343;            // 55
constexpr std::uint32_t SWORDSHATTERING = 53323;     // 63, two-handed
constexpr std::uint32_t SWORDBREAKING = 54446;       // 63, one-handed
constexpr std::uint32_t FALLEN_CRUSADER = 53344;     // 70
constexpr std::uint32_t STONESKIN_GARGOYLE = 62158;  // 72, two-handed
constexpr std::uint32_t NERUBIAN_CARAPACE = 70164;   // 72, one-handed

struct Weapon
{
    bool twoHanded{false};
    bool offHand{false};
};

// The runes for the weapon, best first
inline std::span<std::uint32_t const> Order(bool tank, Weapon const& weapon)
{
    static constexpr std::array<std::uint32_t, 2> DAMAGE{FALLEN_CRUSADER, CINDERGLACIER};
    static constexpr std::array<std::uint32_t, 1> DAMAGE_OFF{RAZORICE};
    static constexpr std::array<std::uint32_t, 4> TANK_TWO{STONESKIN_GARGOYLE, SWORDSHATTERING, FALLEN_CRUSADER,
                                                           CINDERGLACIER};
    static constexpr std::array<std::uint32_t, 4> TANK_ONE{NERUBIAN_CARAPACE, SWORDBREAKING, FALLEN_CRUSADER,
                                                           CINDERGLACIER};
    static constexpr std::array<std::uint32_t, 3> TANK_OFF{NERUBIAN_CARAPACE, SWORDBREAKING, RAZORICE};
    if (!tank)
        return weapon.offHand ? std::span<std::uint32_t const>(DAMAGE_OFF) : DAMAGE;
    if (weapon.offHand)
        return TANK_OFF;
    return weapon.twoHanded ? std::span<std::uint32_t const>(TANK_TWO) : TANK_ONE;
}

inline bool IsRune(std::uint32_t spell)
{
    constexpr std::array<std::uint32_t, 7> RUNES{CINDERGLACIER,   RAZORICE,           SWORDSHATTERING,  SWORDBREAKING,
                                                 FALLEN_CRUSADER, STONESKIN_GARGOYLE, NERUBIAN_CARAPACE};
    return std::find(RUNES.begin(), RUNES.end(), spell) != RUNES.end();
}

// The best rune the bot can put on the weapon: usable(spell) says it knows the rune and the weapon takes it. 0: none
template <typename Usable>
std::uint32_t Best(bool tank, Weapon const& weapon, Usable const& usable)
{
    for (std::uint32_t const spell : Order(tank, weapon))
        if (usable(spell))
            return spell;
    return 0;
}

// The rune the weapon still needs: the best usable one, 0 when the weapon wears it or a better one of its line
// (wears(spell)). A weapon with another enchant needs its rune
template <typename Usable, typename Wears>
std::uint32_t Missing(bool tank, Weapon const& weapon, Usable const& usable, Wears const& wears)
{
    for (std::uint32_t const spell : Order(tank, weapon))
    {
        if (wears(spell))
            return 0;
        if (usable(spell))
            return spell;
    }
    return 0;
}

// The forges and the class trainers of Ebon Hold stand on two levels, about 50 yd apart: a trip that comes to one
// takes the other
constexpr float JOIN_YARDS = 100.0f;

// The forge's stop on an errand trip: behind the last stop beside it (beside(stop)), so a rune a trainer there teaches
// is put on at once. With none there it comes first behind the `lead` hand-ins when the planner named it (ordered),
// else it is left out. True when the trip has the forge's stop
template <typename Stop, typename Beside>
bool PlaceForge(std::vector<Stop>& stops, Stop const& forge, bool ordered, std::size_t lead, Beside const& beside)
{
    auto const last = std::find_if(stops.rbegin(), stops.rend(), beside);
    if (last != stops.rend())
        stops.insert(last.base(), forge);
    else if (ordered)
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(std::min(lead, stops.size())), forge);
    else
        return false;
    return true;
}
}  // namespace RuneRules

#endif
