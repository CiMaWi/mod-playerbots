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

// Survive: Barkskin at medium health, kept for a fight that turns (KC.219)
inline constexpr auto BarkskinRow = spec::Rows(spec::Defensive("barkskin", HealthTier::Medium));

// Survive, feral: Survival Instincts at low health
inline constexpr auto InstinctsRows = spec::Rows(spec::Defensive("survival instincts", HealthTier::Low));

// Dispel, option "cure": Remove Curse, then Abolish Poison on the party (Cure Poison is its action's alternative)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("remove curse on party", DispelOn::Party, DispelType::Curse).Option("cure"),
               spec::Dispel("abolish poison on party", DispelOn::Party, DispelType::Poison).Option("cure"));

// Dispel, feral: the same while solo, with no option (a grouped feral has a healer; KC.219)
inline constexpr auto FeralCureRows =
    spec::Rows(spec::Dispel("remove curse on party", DispelOn::Party, DispelType::Curse).When(spec::Solo()),
               spec::Dispel("abolish poison on party", DispelOn::Party, DispelType::Poison).When(spec::Solo()));

// Heal: Regrowth on the bot at low health, Healing Touch before Regrowth is known; the heal steps out of the form
// through its action's prerequisites, which wait for the mana of the heal and the form's return (KC.219)
inline constexpr auto SelfHealRows = spec::Rows(
    spec::Heal("regrowth", HealthTier::Low, spec::HealScope::Self),
    spec::Heal("healing touch", HealthTier::Low, spec::HealScope::Self).Requires(spec::NotKnows("regrowth")));

// Heal, feral: the same while solo (a grouped feral has a healer, and a tank does not leave its form)
inline constexpr auto SoloSelfHealRows =
    spec::Rows(spec::Heal("regrowth", HealthTier::Low, spec::HealScope::Self).When(spec::Solo()),
               spec::Heal("healing touch", HealthTier::Low, spec::HealScope::Self)
                   .Requires(spec::NotKnows("regrowth"))
                   .When(spec::Solo()));

// Move, feral: Dash while the bot carries a flag and toward an enemy flag carrier
inline constexpr auto DashRows =
    spec::Rows(spec::MoveTool("dash", spec::Purpose::Escape).Instead("player has flag"),
               spec::MoveTool("dash", spec::Purpose::Close).Instead("enemy flagcarrier near"));

// Rotation, at its head, the hold: Cyclone, Hibernate, Entangling Roots on the hold's target
inline constexpr auto CcRows = spec::Rows(spec::Control("cyclone on cc"), spec::Control("hibernate on cc"),
                                          spec::Control("entangling roots on cc"));

// Feral: the same while solo; the hold steps out of the form through its action's prerequisites (a solo feral spends
// its form's power on it, a grouped one, above all a tank, keeps its form; KC.224)
inline constexpr auto SoloCcRows =
    spec::Rows(spec::Control("cyclone on cc").When(spec::Solo()), spec::Control("hibernate on cc").When(spec::Solo()),
               spec::Control("entangling roots on cc").When(spec::Solo()));

// Nature's Grasp while attacked (Balance, Restoration: the feral forms refuse it, and a melee druid wants its attacker
// in reach; KC.219)
inline constexpr auto GraspRow =
    spec::Rows(spec::Renewal("nature's grasp", Subject::Self).When(spec::Trigger("being attacked")));

// Rebirth on a party member dead in combat (Balance, Restoration, Cat)
inline constexpr auto RebirthRow =
    spec::Rows(spec::Cooldown("rebirth", spec::CooldownUse::Revive).When(spec::Trigger("combat party member dead")));

// Option "boost", feral: Berserk when a burst is due
inline constexpr auto BerserkRow = spec::Rows(spec::Cooldown("berserk", spec::CooldownUse::Damage).Option("boost"));

// Option "aoe": Hurricane on three enemies (the base ends its channel once the row's count no longer holds, CF.81)
inline constexpr auto HurricaneRows = spec::Rows(spec::Aoe("hurricane", spec::Centre::Ground, 3).Option("aoe"));

// Option "aoe": Insect Swarm, then Moonfire, on an attacker without them
inline constexpr auto SwarmOnAttackerRow =
    spec::Rows(spec::Renewal("insect swarm on attacker", Subject::Attacker).Option("aoe"));
inline constexpr auto MoonfireOnAttackerRow =
    spec::Rows(spec::Renewal("moonfire on attacker", Subject::Attacker).Option("aoe"));

// Filler: melee, which acts only in reach
inline constexpr auto FillerRow = spec::Rows(spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): the cat's Dash away while a chaser is in strike reach
inline constexpr auto FleeDashRow =
    spec::Rows(spec::MoveTool("dash", spec::Purpose::Escape).Instead("fleeing in reach"));
}  // namespace druid

#endif
