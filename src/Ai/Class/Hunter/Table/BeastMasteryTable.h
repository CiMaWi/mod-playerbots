/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BEASTMASTERYTABLE_H
#define PLAYERBOTS_BEASTMASTERYTABLE_H

#include "HunterRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Beast Mastery hunter's combat (combat-foundation CFK6), one table at every level: rows in band order, the
// rotation in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays

namespace hunter
{
inline constexpr auto BeastMasteryRows = spec::Rows(
    // Survive, Dispel, Move
    DefenceRows, EscapeRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders; between them the Heal band's Mend Pet (KC.19)
    race::RaceRows, PetRows, FleeHinderRows,
    // Rotation
    CallPetRows,
    // only while an enemy is on the hunter, and never beside a tank (the trigger, CF.307; KC.81)
    spec::Cooldown("intimidation", spec::CooldownUse::Threat).When(spec::Trigger("intimidation"), spec::Attackers(1)),
    race::RaceCooldownRows, KillShotRows, AutoShotRow, LongMatchRow, WeakenRow, SnareRows, UpkeepRows, UtilityRows,
    spec::Cooldown("bestial wrath", spec::CooldownUse::Damage),
    spec::Cooldown("kill command", spec::CooldownUse::Damage).When(spec::Lacks("kill command")),
    spec::Spender("immolation trap").When(spec::Trigger("enemy within melee")), DrainRows,
    spec::Recover("viper sting", spec::ManaTier::Low),
    spec::Renewal("serpent sting", Subject::TargetMine)
        .When(spec::TargetLacks("scorpid sting", spec::Mine), spec::TargetLacks("viper sting", spec::Mine)),
    spec::Renewal("serpent sting on attacker", Subject::Attacker).Effect("serpent sting"),
    // no armor reduces Arcane Shot, an instant; Explosive Shot shares its cooldown and does more (KC.80)
    spec::Spender("aimed shot"), spec::Spender("arcane shot").Requires(spec::NotKnows("explosive shot")),
    spec::Spender("steady shot"),
    // Filler: Auto Shot, then melee where Auto Shot is too close (CF10b: a hunter in melee reach had no filler)
    spec::Filler("auto shot"), spec::Filler("melee"));

inline constexpr spec::Table BeastMasteryTable{
    "bm", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED, BeastMasteryRows, TrapWeave, FleeTrigger};
}  // namespace hunter

#endif
