/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUEROWS_H
#define PLAYERBOTS_ROGUEROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Rogue row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, the stealth set as
// rows of every table with no option (CF.42), and the options (aoe, boost, cc, stealth), cut where the spec tables'
// rows fall between their old numbers. An opener is due only while stealthed (the Opener kind's gate, INTERFACE 15.3)

namespace rogue
{
using spec::HealthTier;
using spec::Subject;

// Survive: Evasion and Feint at low health, Cloak of Shadows at critical health, Vanish on threat
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("evasion", HealthTier::Low), spec::Defensive("feint", HealthTier::Low),
               spec::Defensive("cloak of shadows", HealthTier::Critical),
               spec::Defensive("vanish", HealthTier::Low).Instead("medium threat"));

// Interrupt: Kick, Kidney Shot (a stun stops any cast of a unit it lands on: CF.125), Kick on an enemy healer
inline constexpr auto InterruptRows = spec::Rows(spec::Interrupt("kick"), spec::Interrupt("kidney shot"),
                                                 spec::Interrupt("kick on enemy healer", spec::Who::EnemyHealer));

// Move, at its head: Stealth for a crowd-control target (option "cc"), on the engaged target (option "stealth") and
// on the approach to a target out of melee
inline constexpr auto FormRows = spec::Rows(spec::Form("stealth").When(spec::Trigger("sap")).Option("cc"),
                                            spec::Form("stealth").Instead("stealth").Option("stealth"),
                                            spec::Form("stealth").When(spec::Trigger("enemy out of melee")));

// Move: the stealth set's Sprint at an enemy flag carrier, Cheap Shot on a cast to interrupt, the set's Sprint
inline constexpr auto StealthMoveRows =
    spec::Rows(spec::MoveTool("sprint", spec::Purpose::Close).Instead("enemy flagcarrier near"),
               spec::Opener("cheap shot").When(spec::Trigger("kick")),
               spec::Opener("cheap shot").When(spec::Trigger("kick on enemy healer")),
               spec::MoveTool("sprint", spec::Purpose::Close).Instead("sprint"));

// Move, after the spec openers: Sprint on the approach
inline constexpr auto SprintRow = spec::Rows(spec::MoveTool("sprint", spec::Purpose::Close));

// Move, its last rows: the stealth set's openers by position, Garrote as Ambush's link
inline constexpr auto PositionalOpenerRows =
    spec::Rows(spec::Opener("ambush").When(spec::Trigger("behind target")),
               spec::Opener("garrote").When(spec::Trigger("behind target")),
               spec::Opener("cheap shot").When(spec::Trigger("not behind target")));

// Rotation, at its head: Sap on a crowd-control target (option "cc")
inline constexpr auto SapRow = spec::Rows(spec::Control("sap").Instead("sap").Option("cc"));

// Tricks of the Trade on the main tank at low tank threat
inline constexpr auto TricksRow =
    spec::Rows(spec::Cooldown("tricks of the trade on main tank").Instead("low tank threat"));

// Option "aoe": Blade Flurry on two enemies around the bot
inline constexpr auto FlurryAoeRow = spec::Rows(spec::Aoe("blade flurry", spec::Centre::Self, 2).Option("aoe"));

// Option "boost": Blade Flurry, then Adrenaline Rush, when a burst is due
inline constexpr auto FlurryBoostRow =
    spec::Rows(spec::Cooldown("blade flurry").Instead("blade flurry").Option("boost"));
inline constexpr auto RushRow =
    spec::Rows(spec::Cooldown("adrenaline rush").Instead("adrenaline rush").Option("boost"));

// Option "aoe": Fan of Knives on three enemies around the bot
inline constexpr auto KnivesRow = spec::Rows(spec::Aoe("fan of knives", spec::Centre::Self, 3).Option("aoe"));

// Filler: stealth left with no target (never on the walk to one, INTERFACE 15.35), then melee, which declines while
// stealthed
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("unstealth").Instead("unstealth").When(spec::Trigger("no target")), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): Sprint away while a chaser is in strike reach; Gouge, then Blind, on that chaser
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("sprint", spec::Purpose::Escape).Instead("fleeing in reach"));
inline constexpr auto FleeHinderRows =
    spec::Rows(spec::Control("gouge").Instead("fleeing in reach"), spec::Control("blind").Instead("fleeing in reach"));
}  // namespace rogue

#endif
