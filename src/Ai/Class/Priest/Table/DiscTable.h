/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DISCTABLE_H
#define PLAYERBOTS_DISCTABLE_H

#include "PriestRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Discipline priest healer's combat (combat-foundation CFK4 a), one table at every level. The heal rows are the
// old list's heals in the order of its relevances, equal ones in its order; one row per action of a node (15.9).
// Below each Flash Heal the old fall-back chain (Heal, then Lesser Heal) stands as rows that only a bot without the
// better spell plays. A solo Discipline priest plays "holy dps" (15.2)

namespace priest
{
inline constexpr auto DiscRows = spec::Rows(
    // Survive
    spec::Defensive("pain suppression", HealthTier::Critical), SurviveRows,
    // Dispel
    CureRows,
    // Heal: a party member the old list protected first (15.16), then the group heals and the tiers
    spec::Heal("pain suppression on party", HealthTier::Critical).Instead("protect party member"),
    spec::Heal("divine hymn", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("prayer of mending on party", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("power word: shield on not full", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("power word: shield on party", HealthTier::Critical),
    spec::Heal("prayer of healing on party", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("penance on party", HealthTier::Critical),
    spec::Heal("prayer of mending on party", HealthTier::Critical),
    spec::Heal("flash heal on party", HealthTier::Critical),
    spec::Heal("heal on party", HealthTier::Critical).Requires(NotKnows("flash heal")),
    spec::Heal("lesser heal on party", HealthTier::Critical).Requires(NotKnows("heal")),
    spec::Heal("prayer of mending on party", HealthTier::Medium, spec::HealScope::Group),
    spec::Heal("power word: shield on not full", HealthTier::Medium, spec::HealScope::Group),
    spec::Heal("power word: shield on party", HealthTier::Low),
    spec::Heal("prayer of mending on party", HealthTier::Low), spec::Heal("penance on party", HealthTier::Low),
    spec::Heal("flash heal on party", HealthTier::Low),
    spec::Heal("heal on party", HealthTier::Low).Requires(NotKnows("flash heal")),
    spec::Heal("lesser heal on party", HealthTier::Low).Requires(NotKnows("heal")),
    spec::Heal("power word: shield on party", HealthTier::Medium),
    spec::Heal("prayer of mending on party", HealthTier::Medium), spec::Heal("penance on party", HealthTier::Medium),
    spec::Heal("flash heal on party", HealthTier::Medium),
    spec::Heal("heal on party", HealthTier::Medium).Requires(NotKnows("flash heal")),
    spec::Heal("lesser heal on party", HealthTier::Medium).Requires(NotKnows("heal")),
    spec::Heal("power word: shield on party", HealthTier::AlmostFull),
    spec::Heal("prayer of mending on party", HealthTier::AlmostFull),
    spec::Heal("renew on party", HealthTier::AlmostFull),
    // Rotation
    RotationRows, ManaRows,
    // option "healer dps"
    HealerDpsRows,
    // Filler: the wand, then the staff or mace
    spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

inline constexpr spec::Table DiscTable{"disc", spec::Role::Healer, STRATEGY_TYPE_HEAL | STRATEGY_TYPE_RANGED, DiscRows};
}  // namespace priest

#endif
