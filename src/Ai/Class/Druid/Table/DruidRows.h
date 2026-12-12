/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDROWS_H
#define PLAYERBOTS_DRUIDROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Druid row groups (combat-foundation INTERFACE §9): the old generic and feral lists and the option branches the tabs
// share (cure, cc, boost, aoe), cut where the spec tables' rows fall between their old numbers. A tab's form is its
// table's Form row; a spell a form refuses steps out of it through its action's prerequisites (druid::LeaveFormFor)

namespace druid
{
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;
using spec::Subject;

// Survive: Barkskin at almost full health
inline constexpr auto BarkskinRow = spec::Rows(spec::Defensive("barkskin", HealthTier::AlmostFull));

// Survive, feral: Survival Instincts at low health, Barkskin as its link on the same tier
inline constexpr auto InstinctsRows =
    spec::Rows(spec::Defensive("survival instincts", HealthTier::Low), spec::Defensive("barkskin", HealthTier::Low));

// Dispel, option "cure": Remove Curse, then Abolish Poison on the party (Cure Poison is its action's alternative)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("remove curse on party", DispelOn::Party, DispelType::Curse).Option("cure"),
               spec::Dispel("abolish poison on party", DispelOn::Party, DispelType::Poison).Option("cure"));

// Move, feral: Dash while the bot carries a flag and toward an enemy flag carrier
inline constexpr auto DashRows =
    spec::Rows(spec::MoveTool("dash", spec::Purpose::Escape).Instead("player has flag"),
               spec::MoveTool("dash", spec::Purpose::Close).Instead("enemy flagcarrier near"));

// Rotation, at its head, option "cc": Cyclone, Hibernate, Entangling Roots on a crowd-control target
inline constexpr auto CcRows =
    spec::Rows(spec::Control("cyclone on cc").Instead("cyclone").Option("cc"),
               spec::Control("hibernate on cc").Instead("hibernate").Option("cc"),
               spec::Control("entangling roots on cc").Instead("entangling roots").Option("cc"));

// The cat's: the same while Predator's Swiftness makes them instant
inline constexpr auto CatCcRows = spec::Rows(
    spec::Control("cyclone on cc").Instead("cyclone").When(spec::Trigger("predator's swiftness")).Option("cc"),
    spec::Control("hibernate on cc").Instead("hibernate").When(spec::Trigger("predator's swiftness")).Option("cc"),
    spec::Control("entangling roots on cc")
        .Instead("entangling roots")
        .When(spec::Trigger("predator's swiftness"))
        .Option("cc"));

// Nature's Grasp while attacked
inline constexpr auto GraspRow =
    spec::Rows(spec::Renewal("nature's grasp", Subject::Self).When(spec::Trigger("being attacked")));

// Rebirth on a party member dead in combat (Balance, Restoration, Cat)
inline constexpr auto RebirthRow =
    spec::Rows(spec::Cooldown("rebirth").When(spec::Trigger("combat party member dead")));

// Option "boost", feral: Berserk when a burst is due
inline constexpr auto BerserkRow = spec::Rows(spec::Cooldown("berserk").Instead("berserk").Option("boost"));

// Option "aoe": Hurricane on three enemies, its channel cancelled once it no longer pays
inline constexpr auto HurricaneRows =
    spec::Rows(spec::Aoe("hurricane", spec::Centre::Ground, 3).Option("aoe"),
               spec::Spender("cancel channel").When(spec::Trigger("hurricane channel check")).Option("aoe"));

// Option "aoe": Insect Swarm, then Moonfire, on an attacker without them
inline constexpr auto SwarmOnAttackerRow = spec::Rows(
    spec::Renewal("insect swarm on attacker", Subject::TargetMine).Instead("insect swarm on attacker").Option("aoe"));
inline constexpr auto MoonfireOnAttackerRow = spec::Rows(
    spec::Renewal("moonfire on attacker", Subject::TargetMine).Instead("moonfire on attacker").Option("aoe"));

// Filler: melee, which acts only in reach
inline constexpr auto FillerRow = spec::Rows(spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): the cat's Dash away while a chaser is in strike reach
inline constexpr auto FleeDashRow =
    spec::Rows(spec::MoveTool("dash", spec::Purpose::Escape).Instead("fleeing in reach"));
}  // namespace druid

#endif
