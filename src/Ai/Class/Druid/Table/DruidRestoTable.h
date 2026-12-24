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

// The Restoration druid's combat (combat-foundation CFK12, KC.220, KC.221), one table at every level: rows in band
// order. Tree of Life heads the Move band while grouped (its form tested by id: another druid's party aura shares its
// name), and a grouped druid that knows it does no healer damage; a solo druid takes no form. The single-target ladders
// spend the cheap heals first and Swiftmend only on a member carrying the bot's heal over time; Wild Growth is one
// group row; Lifebloom rolls on the tank

namespace druid
{
using spec::HealScope;

inline constexpr auto RestoRows = spec::Rows(
    // Survive, Dispel
    BarkskinRow, CureRows,
    // Move, at its head: Tree of Life while grouped
    spec::Form("tree form").Instead("tree form").When(spec::Grouped()),
    // Flight (awareness AS12b): the move tools and the racials
    race::RaceRows,
    // Heal: Nature's Swiftness at critical health, the Healing Touch it makes instant right under it; that one on any
    // tier, as the old link: the patient often recovers during the global cooldown, and a critical tier then lets a
    // lower heal spend the instant cast
    spec::Heal("nature's swiftness", HealthTier::Critical).AtOnce(),
    spec::Heal("healing touch on party", HealthTier::AlmostFull).When(spec::Trigger("nature's swiftness active")),
    // critical: Swiftmend (on a member carrying the bot's Rejuvenation or Regrowth), Nourish, Regrowth; Tranquility for
    // the group (option "tranquility"); then Healing Touch
    spec::Heal("swiftmend on party", HealthTier::Critical), spec::Heal("nourish on party", HealthTier::Critical),
    spec::Heal("regrowth on party", HealthTier::Critical),
    spec::Heal("tranquility", HealthTier::Low, HealScope::GroupHard).Option("tranquility"),
    spec::Heal("healing touch on party", HealthTier::Critical),
    // several members hurt: Wild Growth (the group heal setting)
    spec::Heal("wild growth on party", HealthTier::Medium, HealScope::Group),
    // low
    spec::Heal("swiftmend on party", HealthTier::Low), spec::Heal("nourish on party", HealthTier::Low),
    spec::Heal("regrowth on party", HealthTier::Low), spec::Heal("healing touch on party", HealthTier::Low),
    // medium: the cheap heals
    spec::Heal("rejuvenation on party", HealthTier::Medium), spec::Heal("nourish on party", HealthTier::Medium),
    spec::Heal("regrowth on party", HealthTier::Medium),
    // almost full
    spec::Heal("rejuvenation on party", HealthTier::AlmostFull),
    // Rotation: Lifebloom kept at three stacks on the tank (its action refreshes it with under 2 s left: it rolls; in a
    // 2v2 arena on a hurt friend only, ThriftRules.h)
    CcRows, GraspRow, RebirthRow, spec::Recover("innervate", spec::ManaTier::Low), HurricaneRows,
    race::RaceCooldownRows, spec::Renewal("lifebloom on main tank", Subject::Tank).Stacks(3),
    // option "blanketing": Wild Growth, then Rejuvenation, on a group member without it
    spec::Renewal("wild growth blanket", Subject::Party).When(spec::Grouped()).Option("blanketing"),
    spec::Renewal("rejuvenation blanket", Subject::Party).When(spec::Grouped()).Option("blanketing"),
    // option "healer dps" (INTERFACE 15.27 Q3), between the "aoe" rows by the old numbers; none for a grouped druid
    // that knows Tree of Life (the trigger); the form refuses the "aoe" rows' spells too
    spec::Renewal("moonfire", Subject::TargetMine)
        .When(spec::Trigger("healer should attack and not blanketing"), spec::Trigger("mana to spare"))
        .Option("healer dps"),
    spec::Renewal("insect swarm on attacker", Subject::Attacker)
        .When(spec::Trigger("healer should attack and not blanketing"))
        .Option("aoe"),
    spec::Spender("wrath").When(spec::Trigger("healer should attack and not blanketing")).Option("healer dps"),
    spec::Renewal("moonfire on attacker", Subject::Attacker)
        .When(spec::Trigger("healer should attack and not blanketing"), spec::Trigger("mana to spare"))
        .Option("aoe"),
    spec::Spender("starfire").When(spec::Trigger("healer should attack and not blanketing")).Option("healer dps"),
    // Filler
    FillerRow);

inline constexpr spec::Table RestoTable{"resto", spec::Role::Healer, STRATEGY_TYPE_RANGED | STRATEGY_TYPE_HEAL,
                                        RestoRows};
}  // namespace druid

#endif
