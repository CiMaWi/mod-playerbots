/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RESTOTABLE_H
#define PLAYERBOTS_RESTOTABLE_H

#include "ShamanRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Restoration shaman's combat (combat-foundation CFK5), one table at every level: rows in band order, the heals by
// tier in the old list's order; walking into a party member's reach and away from a foe are the role's nodes. With
// nothing due the bot swings at its target where it stands (the filler)

namespace shaman
{
using spec::HealScope;
using spec::HealthTier;

inline constexpr auto RestoRows = spec::Rows(
    // Survive
    spec::Defensive("stoneclaw totem", HealthTier::Low), StoneclawShieldRow,
    // "mana to spare" (ThriftRules.h, VM25): not for this table's healer in an arena once the gates are open
    // Dispel: the party's cures, ungated, Cure Toxins right under the poison and disease rows as their fall-back
    // (INTERFACE 15.20, 15.22); then the option's rows, which merge with these by name
    spec::Dispel("cleanse spirit poison on party", DispelOn::Party, DispelType::Poison),
    spec::Dispel("cure toxins poison on party", DispelOn::Party, DispelType::Poison),
    spec::Dispel("cleanse spirit disease on party", DispelOn::Party, DispelType::Disease),
    spec::Dispel("cure toxins disease on party", DispelOn::Party, DispelType::Disease),
    spec::Dispel("cleanse spirit curse on party", DispelOn::Party, DispelType::Curse),
    spec::Dispel("purge", DispelOn::Enemy, DispelType::Magic).When(spec::Trigger("mana to spare")), CureRows,
    // Interrupt
    spec::Interrupt("wind shear"), spec::Interrupt("wind shear on enemy healer", spec::Who::EnemyHealer),
    // Flight (awareness AS12b): the move tools and the racials
    race::RaceRows,
    // Heal
    // the emergency (KC.72): both cooldowns, then the Healing Wave Nature's Swiftness makes instant, at any patient
    // below almost full (the druid's form: a patient who recovers does not leave it to a lower heal)
    spec::Heal("nature's swiftness", HealthTier::Critical).AtOnce(),
    spec::Heal("tidal force", HealthTier::Critical).AtOnce(),
    spec::Heal("healing wave on party", HealthTier::AlmostFull).When(spec::Has("nature's swiftness")),
    spec::Heal("riptide on party", HealthTier::Medium, HealScope::Group),
    spec::Heal("riptide on party", HealthTier::Critical),
    spec::Heal("lesser healing wave on party", HealthTier::Critical),
    spec::Heal("healing wave on party", HealthTier::Critical),
    // the group heal with a cast time, below every heal for a dying member (KE.9)
    spec::Heal("chain heal on party", HealthTier::Medium, HealScope::Group),
    spec::Heal("riptide on party", HealthTier::Low), spec::Heal("healing wave on party", HealthTier::Low),
    spec::Heal("lesser healing wave on party", HealthTier::Low), spec::Heal("riptide on party", HealthTier::Medium),
    spec::Heal("healing wave on party", HealthTier::Medium),
    spec::Heal("lesser healing wave on party", HealthTier::Medium),
    spec::Heal("riptide on party", HealthTier::AlmostFull),
    spec::Heal("lesser healing wave on party", HealthTier::AlmostFull),
    // Rotation: the pet's rows head it (INTERFACE 15.6)
    PetRows,
    spec::Renewal("call of the elements", Subject::Totem)
        .Instead("call of the elements")
        .When(spec::Trigger("mana to spare")),
    AnswerTotemRows, SnareRow, CasterTotemRows, race::RaceCooldownRows, LustRows,
    spec::Renewal("earth shield on main tank", Subject::Tank), spec::Recover("mana tide totem", spec::ManaTier::Medium),
    spec::Renewal("water shield", Subject::Self),
    // option "healer dps": damage while nobody needs a heal
    spec::Aoe("chain lightning", spec::Centre::Target, 3)
        .When(spec::Trigger("healer should attack"))
        .Option("healer dps"),
    spec::Renewal("flame shock", Subject::TargetMine)
        .When(spec::Trigger("healer should attack"), spec::Trigger("mana to spare"))
        .Option("healer dps"),
    spec::Spender("lava burst").When(spec::Trigger("healer should attack")).Option("healer dps"),
    spec::Spender("lightning bolt")
        .When(spec::Trigger("healer should attack"), spec::Trigger("mana to strike"))
        .Option("healer dps"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table RestoTable{"resto", spec::Role::Healer, STRATEGY_TYPE_RANGED | STRATEGY_TYPE_HEAL,
                                        RestoRows};
}  // namespace shaman

#endif
