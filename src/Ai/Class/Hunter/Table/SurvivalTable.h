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
    // Survive, Dispel, Move; at its head a neighbour of the target is held before the fight (awareness-5 AX7d3)
    DefenceRows, spec::ReachHold(), spec::HoldFirst("wyvern sting"), EscapeRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders; between them the Heal band's Mend Pet (KC.19)
    race::RaceRows, PetRows, FleeHinderRows,
    // Rotation
    CallPetRows, race::RaceCooldownRows, KillShotRows, AutoShotRow, WeakenRow, SnareRows, UpkeepRows,
    spec::Spender("explosive shot"),
    // the second enemy sleeps at range, before the trap, which lies at the hunter's feet (KC.82)
    spec::Control("wyvern sting"), UtilityRows,
    spec::Cooldown("kill command", spec::CooldownUse::Damage).When(spec::Lacks("kill command")),
    // Black Arrow cannot be shot in melee reach, so a single enemy there gets the trap, which shares its cooldown
    spec::Renewal("black arrow", Subject::TargetMine),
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

inline constexpr spec::Table SurvivalTable{"surv",       spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                           SurvivalRows, TrapWeave,          FleeTrigger};
}  // namespace hunter

#endif
