/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENHANCEMENTTABLE_H
#define PLAYERBOTS_ENHANCEMENTTABLE_H

#include "ShamanRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Enhancement shaman's combat (combat-foundation CFK5), one table at every level: rows in band order, the rotation
// in the old list's order at level 80, the options' rows placed among it; walking into melee reach is the role's node,
// and the melee swing, Lava Lash's old fall-back, is the filler

namespace shaman
{
inline constexpr auto EnhancementRows = spec::Rows(
    // Survive
    spec::Defensive("shamanistic rage", spec::HealthTier::Low),
    spec::Defensive("stoneclaw totem", spec::HealthTier::Low), StoneclawShieldRow,
    // Dispel
    spec::Dispel("purge", spec::DispelOn::Enemy, spec::DispelType::Magic), CureRows,
    // Interrupt
    spec::Interrupt("wind shear"), spec::Interrupt("wind shear on enemy healer", spec::Who::EnemyHealer),
    // Move, at its head: a neighbour of the target is held before the fight (awareness-5 AX7d3)
    spec::ReachHold(), spec::HoldFirst("hex"),
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows,
    // Heal: the bot's own at the low tier (KC.65)
    MaelstromHealRows,
    // Rotation: the hold heads it (KC.71), then the pet's rows, Spirit Walk with them (INTERFACE 15.6)
    spec::Control("hex"), PetRows, spec::Pet("spirit walk").Instead("spirit walk ready"),
    spec::Renewal("call of the elements", Subject::Totem)
        .Instead("call of the elements")
        .When(spec::Trigger("enemy within melee")),
    AnswerTotemRows, CatchRow, CasterTotemRows, race::RaceCooldownRows, LustRows,
    spec::Cooldown("fire elemental totem melee", spec::CooldownUse::Damage).Option("boost"),
    spec::Aoe("fire nova", spec::Centre::Totem, 3).Option("aoe"),
    spec::Recover("shamanistic rage", spec::ManaTier::Medium),
    // Maelstrom Weapon's instant casts: at five stacks, then at four only out of melee reach (the swings soon bring
    // the fifth)
    spec::Aoe("chain lightning", spec::Centre::Target, 2).When(spec::Has("maelstrom weapon", 5)).Option("aoe"),
    spec::Aoe("chain lightning", spec::Centre::Target, 2)
        .When(spec::Has("maelstrom weapon", 4), spec::Trigger("enemy out of melee"))
        .Option("aoe"),
    spec::Proc("lightning bolt", "maelstrom weapon", spec::Subject::Target, 5),
    spec::Proc("lightning bolt", "maelstrom weapon", spec::Subject::Target, 4)
        .When(spec::Trigger("enemy out of melee")),
    spec::Renewal("flame shock", Subject::TargetMine), spec::Renewal("lightning shield", Subject::Self),
    // the old default actions; Feral Spirit is a short summon used as an attack cooldown, Fire Nova on a foe in melee
    // reach asks for no count but for half the mana (KC.68)
    spec::Spender("stormstrike"), spec::Cooldown("feral spirit", spec::CooldownUse::Damage),
    spec::Spender("earth shock"), spec::Spender("lava lash"),
    spec::Spender("fire nova").When(spec::Trigger("enemy within melee"), spec::PowerAtLeast(50)).Option("aoe"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table EnhancementTable{"enh", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                              EnhancementRows};
}  // namespace shaman

#endif
