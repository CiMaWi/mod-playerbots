/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WARLOCKTAP_H
#define _PLAYERBOT_WARLOCKTAP_H

#include <cstdint>

// The warlock's Life Tap rule (class combat KC11b-2, KC.33): one health bound, read by the action (the fight's row)
// and by the trigger (the non-combat upkeep), and the Dark Pact that takes the pet's mana when the tap may not.
// Pure functions: the callers pass what they read.
namespace WarlockTap
{
// The tap costs health: it is allowed only while health stands above the medium health line (65 %)
constexpr bool HealthAllows(uint8_t healthPct, uint8_t mediumHealth) { return healthPct > mediumHealth; }

// With enemy players about, the health is what they fight for: the tap waits until the mana runs out (VM9)
constexpr uint8_t DRY_MANA_PCT = 20;
constexpr bool ManaAsksAmongPlayers(uint8_t manaPct) { return manaPct <= DRY_MANA_PCT; }

// The non-combat upkeep's trigger: a mana user below 85 % mana whose health allows the tap. Not while a rest runs and
// the bot can drink (AX18): the tap would fall between two pieces of its meal. Without a drink, tap and eat fills it up
constexpr bool UpkeepDue(uint8_t healthPct, uint8_t mediumHealth, bool hasMana, uint8_t manaPct, bool rests,
                         bool canDrink)
{
    return HealthAllows(healthPct, mediumHealth) && hasMana && manaPct < 85 && !(rests && canDrink);
}

// Dark Pact (Affliction): the pet's mana for the bot's, when the tap may not and the pet has mana to give
constexpr bool DarkPactAllows(bool petAlive, uint32_t petMana, uint8_t healthPct, uint8_t mediumHealth)
{
    return petAlive && petMana > 0 && !HealthAllows(healthPct, mediumHealth);
}
}  // namespace WarlockTap

#endif
