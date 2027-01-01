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

// Survive (KC.202): Evasion at low health, against two attackers below medium health already, Cloak of Shadows at
// critical health, in arenas at low health (pvp-2 VZ10); on threat Feint (10 s), then Vanish (3 min), each due only
// with an able tank. Vanish also for a second opening on a player (PvP class matchups VM11)
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("evasion", HealthTier::Medium).When(spec::Attackers(2)),
               spec::Defensive("evasion", HealthTier::Low), spec::Defensive("cloak of shadows", HealthTier::Critical),
               spec::Defensive("cloak of shadows", HealthTier::Low).When(spec::Trigger(spec::SMALL_DEFENCE)),
               spec::Defensive("dismantle", HealthTier::Medium), spec::Shed("feint"), spec::Shed("vanish"),
               spec::Defensive("vanish", HealthTier::Medium).When(spec::Trigger("second opening")));

// The rotation band's head (KC.202): Kidney Shot, the stun that saves health, on the base's relieve pick; kept for a
// caster's cast while it is also the Interrupt row's spell (CF.318)
inline constexpr auto ReliefRow = spec::Rows(spec::Control("kidney shot on snare target", spec::ControlUse::Relieve));

// Hold (KC.203): Blind, the longer hold, first; Gouge while Blind cools. The hold rule is the base's
inline constexpr auto HoldRows = spec::Rows(spec::Control("blind on cc"), spec::Control("gouge on cc"));

// Interrupt: Kick, Kidney Shot (a stun stops any cast of a unit it lands on: CF.125), Kick on an enemy healer
inline constexpr auto InterruptRows = spec::Rows(spec::Interrupt("kick"), spec::Interrupt("kidney shot"),
                                                 spec::Interrupt("kick on enemy healer", spec::Who::EnemyHealer));

// Move, at its head: Stealth on the approach to a target out of melee
inline constexpr auto FormRows = spec::Rows(spec::Form("stealth").When(spec::Trigger("enemy out of melee")));

// Move, at its head: a neighbour of the target is held before the fight begins (awareness-5 AX7d2, AX7d3)
inline constexpr auto HoldFirstRows = spec::Rows(spec::ReachHold(), spec::HoldFirst("sap"));

// Move: the stealth set's Sprint at an enemy flag carrier, Cheap Shot on a player it still stuns (VM11) and on a cast
// to interrupt
inline constexpr auto StealthMoveRows =
    spec::Rows(spec::MoveTool("sprint", spec::Purpose::Close).Instead("enemy flagcarrier near"),
               spec::Opener("cheap shot").When(spec::Trigger("opening stun")),
               spec::Opener("cheap shot").When(spec::Trigger("kick")),
               spec::Opener("cheap shot").When(spec::Trigger("kick on enemy healer")));

// Move, after the spec openers: Sprint on the approach, the one gap closer (KC.208)
inline constexpr auto SprintRow = spec::Rows(spec::MoveTool("sprint", spec::Purpose::Close));

// Move, its last rows: the stealth set's openers, Ambush and Garrote from behind, Cheap Shot from anywhere
inline constexpr auto PositionalOpenerRows =
    spec::Rows(spec::Opener("ambush").When(spec::Trigger("behind target")),
               spec::Opener("garrote").When(spec::Trigger("behind target")), spec::Opener("cheap shot"));

// The points on a player (PvP class matchups VM11): the stun it still holds first, and Slice and Dice only from few
inline constexpr auto SliceRows =
    spec::Rows(spec::Spender("kidney shot").When(spec::Trigger("finishing stun")),
               spec::Renewal("slice and dice", Subject::Self).When(spec::Trigger("points for slice and dice")));

// Tricks of the Trade on the main tank: a Redirect row (CF.255)
inline constexpr auto TricksRow = spec::Rows(spec::Redirect("tricks of the trade on main tank"));

// KC16e-4: Tricks of the Trade on a damage dealer of the group in reach, below the tank's Redirect row (the tank's
// threat first); the cooldown rows' cast gate is the spell's 30 s
inline constexpr auto TricksDpsRow =
    spec::Rows(spec::Cooldown("tricks of the trade on dps", spec::CooldownUse::Damage).When(spec::Grouped()));

// Option "aoe": Blade Flurry on two enemies around the bot
inline constexpr auto FlurryAoeRow = spec::Rows(spec::Aoe("blade flurry", spec::Centre::Self, 2).Option("aoe"));

// Option "boost": Blade Flurry, then Adrenaline Rush, when a burst is due
inline constexpr auto FlurryBoostRow =
    spec::Rows(spec::Cooldown("blade flurry", spec::CooldownUse::Damage).Option("boost"));
inline constexpr auto RushRow =
    spec::Rows(spec::Cooldown("adrenaline rush", spec::CooldownUse::Damage).Option("boost"));

// Option "aoe": Fan of Knives on three enemies around the bot
inline constexpr auto KnivesRow = spec::Rows(spec::Aoe("fan of knives", spec::Centre::Self, 3).Option("aoe"));

// Filler: stealth left with no target (never on the walk to one, INTERFACE 15.35), then melee, which declines while
// stealthed
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("unstealth").Instead("unstealth").When(spec::Trigger("no target")), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28) while a chaser is in strike reach: a rogue alone Vanishes, which ends the flight and
// saves the Sprint (in a group the chaser would turn to a mate); else Sprint away; Gouge, then Blind, on that chaser
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("vanish", spec::Purpose::Escape).Instead("fleeing in reach").When(spec::Solo()),
               spec::MoveTool("sprint", spec::Purpose::Escape).Instead("fleeing in reach"));
inline constexpr auto FleeHinderRows =
    spec::Rows(spec::Control("gouge").Instead("fleeing in reach"), spec::Control("blind").Instead("fleeing in reach"));
}  // namespace rogue

#endif
