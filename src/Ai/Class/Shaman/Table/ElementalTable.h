/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ELEMENTALTABLE_H
#define PLAYERBOTS_ELEMENTALTABLE_H

#include "ShamanRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Elemental shaman's combat (combat-foundation CF7), one table at every level: rows in band order, the rotation
// in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays

namespace shaman
{
inline constexpr auto ElementalRows = spec::Rows(
    // Survive
    spec::Defensive("stoneclaw totem", spec::HealthTier::Low), StoneclawShieldRow,
    // Dispel
    spec::Dispel("purge", spec::DispelOn::Enemy, spec::DispelType::Magic), CureRows,
    // Interrupt
    spec::Interrupt("wind shear"), spec::Interrupt("wind shear on enemy healer", spec::Who::EnemyHealer),
    // Move, at its head: a neighbour of the target is held before the fight (awareness-5 AX7d3)
    spec::ReachHold(), spec::HoldFirst("hex"), spec::MoveTool("thunderstorm", spec::Purpose::Escape),
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeThunderstormRow, race::RaceRows,
    // Heal: the bot's own at the low tier (KC.65)
    SelfHealRows,
    // Rotation: the hold heads it (KC.71)
    spec::Control("hex"), PetRows,
    spec::Renewal("call of the elements", Subject::Totem).Instead("call of the elements"), AnswerTotemRows, SnareRow,
    CasterTotemRows, race::RaceCooldownRows, LustRows,
    spec::Cooldown("elemental mastery", spec::CooldownUse::Damage).When(spec::Trigger("elemental mastery")),
    spec::Cooldown("fire elemental totem", spec::CooldownUse::Damage).Option("boost"),
    spec::Aoe("fire nova", spec::Centre::Totem, 3).Option("aoe"), spec::Renewal("water shield", Subject::Self),
    spec::Renewal("lightning shield", Subject::Self).Requires(NotKnows("water shield")),
    spec::Recover("thunderstorm", spec::ManaTier::High),
    // Lava Burst above Chain Lightning (KC.70); its action wants the bot's own Flame Shock on the target
    spec::Renewal("flame shock", Subject::TargetMine), spec::Spender("lava burst"),
    // the old "chain lightning no cd" fired on one target too: its cooldown is the cast gate's
    spec::Spender("chain lightning").Option("aoe"),
    spec::Spender("earth shock").When(spec::Trigger("earth shock execute")), spec::Spender("lightning bolt"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table ElementalTable{"ele", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                            ElementalRows};
}  // namespace shaman

#endif
