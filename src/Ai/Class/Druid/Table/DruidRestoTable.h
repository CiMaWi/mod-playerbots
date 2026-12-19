/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDRESTOTABLE_H
#define PLAYERBOTS_DRUIDRESTOTABLE_H

#include "DruidRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Restoration druid's combat (combat-foundation CFK12), one table at every level: rows in band order, the heals by
// tier in the old list's order. Tree of Life heads the Move band wherever a heal is due (its form tested by id, the old
// trigger's reading); the role's walk to a patient out of range stands above it, its flee below. The healer dps rows
// step out of the form through their actions' prerequisites (druid::LeaveFormFor)

namespace druid
{
using spec::HealScope;

inline constexpr auto RestoRows = spec::Rows(
    // Survive, Dispel
    BarkskinRow, CureRows,
    // Move, at its head: Tree of Life where a heal is due, and without the "healer dps" option
    spec::Form("tree form").Instead("tree form").When(spec::Trigger("party member critical health")),
    spec::Form("tree form").Instead("tree form").When(spec::Trigger("medium group heal setting")).Option("tranquility"),
    spec::Form("tree form").Instead("tree form").When(spec::Trigger("party member low health")),
    spec::Form("tree form").Instead("tree form").When(spec::Trigger("party member medium health")),
    spec::Form("tree form").Instead("tree form").When(spec::Trigger("no healer dps strategy")),
    // Flight (awareness AS12b): the move tools and the racials
    race::RaceRows,
    // Heal: Nature's Swiftness at critical health, the Healing Touch it makes instant right under it; that one on any
    // tier, as the old link: the patient often recovers during the global cooldown, and a critical tier then lets a
    // lower heal spend the instant cast
    spec::Heal("nature's swiftness", HealthTier::Critical),
    spec::Heal("healing touch on party", HealthTier::AlmostFull).When(spec::Trigger("nature's swiftness active")),
    // critical: Swiftmend, Wild Growth, Nourish, Regrowth; Tranquility for the group (option "tranquility"); then
    // Healing Touch
    spec::Heal("swiftmend on party", HealthTier::Critical), spec::Heal("wild growth on party", HealthTier::Critical),
    spec::Heal("nourish on party", HealthTier::Critical), spec::Heal("regrowth on party", HealthTier::Critical),
    spec::Heal("tranquility", HealthTier::Low, HealScope::GroupHard).Option("tranquility"),
    spec::Heal("healing touch on party", HealthTier::Critical),
    // low
    spec::Heal("swiftmend on party", HealthTier::Low), spec::Heal("wild growth on party", HealthTier::Low),
    spec::Heal("nourish on party", HealthTier::Low), spec::Heal("regrowth on party", HealthTier::Low),
    spec::Heal("healing touch on party", HealthTier::Low),
    // medium
    spec::Heal("swiftmend on party", HealthTier::Medium), spec::Heal("wild growth on party", HealthTier::Medium),
    spec::Heal("nourish on party", HealthTier::Medium), spec::Heal("regrowth on party", HealthTier::Medium),
    spec::Heal("healing touch on party", HealthTier::Medium),
    // almost full
    spec::Heal("wild growth on party", HealthTier::AlmostFull),
    spec::Heal("rejuvenation on party", HealthTier::AlmostFull),
    spec::Heal("regrowth on party", HealthTier::AlmostFull),
    // Rotation
    CcRows, GraspRow, RebirthRow, spec::Recover("innervate", spec::ManaTier::Medium), HurricaneRows,
    race::RaceCooldownRows, spec::Proc("lifebloom on main tank", "clearcasting", Subject::Party),
    // option "blanketing": Wild Growth, then Rejuvenation, on a group member without it
    spec::Renewal("wild growth blanket", Subject::Party).Instead("wild growth blanket").Option("blanketing"),
    spec::Renewal("rejuvenation blanket", Subject::Party).Instead("rejuvenation blanket").Option("blanketing"),
    // option "healer dps" (INTERFACE 15.27 Q3), between the "aoe" rows by the old numbers
    spec::Renewal("moonfire", Subject::TargetMine)
        .When(spec::Trigger("healer should attack and not blanketing"))
        .Option("healer dps"),
    SwarmOnAttackerRow,
    spec::Spender("wrath").When(spec::Trigger("healer should attack and not blanketing")).Option("healer dps"),
    MoonfireOnAttackerRow,
    spec::Spender("starfire").When(spec::Trigger("healer should attack and not blanketing")).Option("healer dps"),
    // Filler
    FillerRow);

inline constexpr spec::Table RestoTable{"resto", spec::Role::Healer, STRATEGY_TYPE_RANGED | STRATEGY_TYPE_HEAL,
                                        RestoRows};
}  // namespace druid

#endif
