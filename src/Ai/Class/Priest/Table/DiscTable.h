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
// Below each Flash Heal its old alternatives (Greater Heal, then Heal, then Lesser Heal) stand as the next rows, tried
// when the row above cannot cast (INTERFACE 6: the next row is the alternative). A solo Discipline priest plays
// "holy dps" (15.2)

namespace priest
{
inline constexpr auto DiscRows = spec::Rows(
    // Survive
    spec::Defensive("pain suppression", HealthTier::Critical), SurviveRows,
    // Dispel
    CureRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools and the racials
    race::RaceRows,
    // Heal: a dying member the tool saves first (KE.3), then the instant group heals and the tiers
    spec::Heal("pain suppression on party", HealthTier::Critical, spec::HealScope::Protect),
    spec::Heal("prayer of mending on party", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("power word: shield on not full", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("power word: shield on party", HealthTier::Critical),
    spec::Heal("penance on party", HealthTier::Critical),
    spec::Heal("prayer of mending on party", HealthTier::Critical),
    spec::Heal("flash heal on party", HealthTier::Critical), spec::Heal("greater heal on party", HealthTier::Critical),
    spec::Heal("heal on party", HealthTier::Critical), spec::Heal("lesser heal on party", HealthTier::Critical),
    // the group heals with a cast time, below every heal for a dying member (KE.9)
    spec::Heal("divine hymn", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("prayer of healing on party", HealthTier::Low, spec::HealScope::GroupHard),
    spec::Heal("prayer of mending on party", HealthTier::Medium, spec::HealScope::Group),
    spec::Heal("power word: shield on not full", HealthTier::Medium, spec::HealScope::Group),
    spec::Heal("power word: shield on party", HealthTier::Low),
    spec::Heal("prayer of mending on party", HealthTier::Low), spec::Heal("penance on party", HealthTier::Low),
    spec::Heal("flash heal on party", HealthTier::Low), spec::Heal("greater heal on party", HealthTier::Low),
    spec::Heal("heal on party", HealthTier::Low), spec::Heal("lesser heal on party", HealthTier::Low),
    spec::Heal("power word: shield on party", HealthTier::Medium),
    spec::Heal("prayer of mending on party", HealthTier::Medium), spec::Heal("penance on party", HealthTier::Medium),
    spec::Heal("binding heal on party", HealthTier::Medium).When(spec::HealthBelow(70)),
    spec::Heal("flash heal on party", HealthTier::Medium), spec::Heal("greater heal on party", HealthTier::Medium),
    spec::Heal("heal on party", HealthTier::Medium), spec::Heal("lesser heal on party", HealthTier::Medium),
    spec::Heal("power word: shield on party", HealthTier::AlmostFull),
    spec::Heal("prayer of mending on party", HealthTier::AlmostFull),
    spec::Heal("renew on party", HealthTier::AlmostFull),
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation
    ShieldRows, DuelRows, spec::Renewal("power word: shield on main tank", spec::Subject::Tank), race::RaceCooldownRows,
    RotationRows, ManaRows, InnerFireRows,
    // option "healer dps"
    HealerManaBurnRow, HealerDpsRows,
    // Filler: the wand, then the staff or mace
    spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

inline constexpr spec::Table DiscTable{"disc", spec::Role::Healer, STRATEGY_TYPE_HEAL | STRATEGY_TYPE_RANGED, DiscRows};
}  // namespace priest

#endif
