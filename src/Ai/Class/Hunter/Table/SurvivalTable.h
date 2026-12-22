/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SURVIVALTABLE_H
#define PLAYERBOTS_SURVIVALTABLE_H

#include "HunterRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Survival hunter's combat (combat-foundation CFK6), one table at every level: rows in band order, the rotation
// in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays

namespace hunter
{
inline constexpr auto SurvivalRows = spec::Rows(
    // Survive, Dispel, Move
    DefenceRows, EscapeRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders; between them the Heal band's Mend Pet (KC.19)
    race::RaceRows, PetRows, FleeHinderRows,
    // Rotation
    CallPetRows, race::RaceCooldownRows, UpkeepRows,
    // Explosive Shot while Lock and Load is known (the talent's aura), the shots' cooldown gating it; a lower rank
    // only while none of the bot's own Explosive Shots is on the target (INTERFACE 15.25)
    spec::Spender("explosive shot rank 4").When(spec::Has("lock and load")),
    spec::Spender("explosive shot rank 3")
        .When(spec::Has("lock and load"), spec::TargetLacks("explosive shot", spec::Owner::Mine)),
    spec::Spender("explosive shot rank 2")
        .When(spec::Has("lock and load"), spec::TargetLacks("explosive shot", spec::Owner::Mine)),
    spec::Spender("explosive shot rank 1")
        .When(spec::Has("lock and load"), spec::TargetLacks("explosive shot", spec::Owner::Mine)),
    UtilityRows, spec::Cooldown("kill command", spec::CooldownUse::Damage).When(spec::Lacks("kill command")),
    spec::Spender("kill shot").When(spec::Trigger("target critical health")),
    // Black Arrow cannot be shot in melee reach, so a single enemy there gets the trap, which shares its cooldown
    spec::Renewal("black arrow", Subject::TargetMine),
    spec::Spender("immolation trap").When(spec::Trigger("enemy within melee")),
    spec::Recover("viper sting", spec::ManaTier::Low),
    spec::Renewal("serpent sting", Subject::TargetMine)
        .When(spec::TargetLacks("scorpid sting", spec::Mine), spec::TargetLacks("viper sting", spec::Mine)),
    spec::Renewal("serpent sting on attacker", Subject::Attacker).Effect("serpent sting"),
    // the old defaults
    spec::Cooldown("kill command", spec::CooldownUse::Damage), spec::Spender("kill shot"),
    spec::Spender("serpent sting"), spec::Spender("aimed shot"), spec::Spender("arcane shot"),
    spec::Spender("steady shot"),
    // Filler: Auto Shot, then melee where Auto Shot is too close (CF10b: a hunter in melee reach had no filler)
    spec::Filler("auto shot"), spec::Filler("melee"));

inline constexpr spec::Table SurvivalTable{"surv",       spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                           SurvivalRows, TrapWeave,          FleeTrigger};
}  // namespace hunter

#endif
