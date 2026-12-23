/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MARKSMANSHIPTABLE_H
#define PLAYERBOTS_MARKSMANSHIPTABLE_H

#include "HunterRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Marksmanship hunter's combat (combat-foundation CFK6), one table at every level: rows in band order, the
// rotation in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays

namespace hunter
{
inline constexpr auto MarksmanshipRows = spec::Rows(
    // Survive, Dispel
    DefenceRows,
    // Interrupt: Silencing Shot on the target's cast
    spec::Interrupt("silencing shot"), spec::Interrupt("silencing shot on enemy healer", spec::Who::EnemyHealer),
    // Move
    EscapeRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows, FleeHinderRows,
    // Rotation
    PetRows, race::RaceCooldownRows, UpkeepRows, UtilityRows,
    spec::Cooldown("kill command", spec::CooldownUse::Damage).When(spec::Lacks("kill command")),
    spec::Spender("kill shot").When(spec::Trigger("target critical health")),
    spec::Recover("viper sting", spec::ManaTier::Low),
    spec::Renewal("serpent sting", Subject::TargetMine)
        .When(spec::TargetLacks("scorpid sting", spec::Mine), spec::TargetLacks("viper sting", spec::Mine)),
    spec::Renewal("serpent sting on attacker", Subject::Attacker).Instead("serpent sting on attacker"),
    // the old defaults; Arcane Shot's action wants Explosive Shot known (HUNTER-01)
    spec::Cooldown("kill command", spec::CooldownUse::Damage), spec::Spender("kill shot"),
    spec::Spender("serpent sting"), spec::Spender("chimera shot"), spec::Spender("aimed shot"),
    spec::Spender("arcane shot"), spec::Spender("steady shot"),
    // Filler: Auto Shot, then melee where Auto Shot is too close (CF10b: a hunter in melee reach had no filler)
    spec::Filler("auto shot"), spec::Filler("melee"));

inline constexpr spec::Table MarksmanshipTable{
    "mm", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED, MarksmanshipRows, TrapWeave, FleeTrigger};
}  // namespace hunter

#endif
