/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HOLYHEALTABLE_H
#define PLAYERBOTS_HOLYHEALTABLE_H

#include "PriestRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Holy priest healer's combat (combat-foundation CF7), one table at every level. The heal rows are the old
// list's heals by tier and scope in its order. The old alternatives stand as the next rows, tried when the row above
// cannot cast (INTERFACE 6, 15.21): Heal, then Lesser Heal below each Greater Heal, and the critical Greater Heal below
// the critical Flash Heal; the lower Flash Heals' alternatives are the Greater Heal rows above them, live at the same
// health. No heal waits for a form: Holy has none

namespace priest
{
using spec::HealScope;

inline constexpr auto HolyHealRows = spec::Rows(
    // Survive
    SurviveRows,
    // Dispel
    CureRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools and the racials
    race::RaceRows,
    // Heal
    spec::Heal("guardian spirit on party", HealthTier::Critical),
    spec::Heal("prayer of mending on party", HealthTier::Low, HealScope::GroupHard),
    spec::Heal("power word: shield on party", HealthTier::Critical),
    spec::Heal("circle of healing on party", HealthTier::Low, HealScope::GroupHard),
    spec::Heal("prayer of mending on party", HealthTier::Critical),
    spec::Heal("flash heal on party", HealthTier::Critical), spec::Heal("greater heal on party", HealthTier::Critical),
    spec::Heal("heal on party", HealthTier::Critical), spec::Heal("lesser heal on party", HealthTier::Critical),
    // the group heals with a cast time, below every heal for a dying member (KE.9)
    spec::Heal("divine hymn", HealthTier::Low, HealScope::GroupHard),
    spec::Heal("prayer of healing on party", HealthTier::Low, HealScope::GroupHard),
    spec::Heal("prayer of mending on party", HealthTier::Medium, HealScope::Group),
    spec::Heal("circle of healing on party", HealthTier::Medium, HealScope::Group),
    spec::Heal("binding heal on party", HealthTier::Medium).When(spec::HealthBelow(70)),
    spec::Heal("greater heal on party", HealthTier::Medium), spec::Heal("heal on party", HealthTier::Medium),
    spec::Heal("lesser heal on party", HealthTier::Medium), spec::Heal("circle of healing on party", HealthTier::Low),
    spec::Heal("prayer of mending on party", HealthTier::Low), spec::Heal("greater heal on party", HealthTier::Low),
    spec::Heal("heal on party", HealthTier::Low), spec::Heal("lesser heal on party", HealthTier::Low),
    spec::Heal("flash heal on party", HealthTier::Low), spec::Heal("circle of healing on party", HealthTier::Medium),
    spec::Heal("prayer of mending on party", HealthTier::Medium), spec::Heal("flash heal on party", HealthTier::Medium),
    spec::Heal("renew on party", HealthTier::AlmostFull),
    spec::Heal("prayer of mending on party", HealthTier::AlmostFull),
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation
    ShieldRows, DuelRows, race::RaceCooldownRows, RotationRows, ManaRows, InnerFireRows,
    // option "healer dps"
    HealerManaBurnRow, HealerDpsRows,
    // Filler: the wand, then the staff or mace
    spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

inline constexpr spec::Table HolyHealTable{"holy heal", spec::Role::Healer, STRATEGY_TYPE_HEAL | STRATEGY_TYPE_RANGED,
                                           HolyHealRows};
}  // namespace priest

#endif
