/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUECOMBATTABLE_H
#define PLAYERBOTS_ROGUECOMBATTABLE_H

#include "RogueRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Combat rogue's combat (combat-foundation CFK11), one table at every level: rows in band order, the rotation in
// the old list's order; a spell not learned yet stands unknown and the next row plays. Energy and combo points by the
// atoms (INTERFACE 15.5)

namespace rogue
{
inline constexpr auto CombatRows = spec::Rows(
    // Survive, Interrupt
    SurviveRows, InterruptRows,
    // Move: Stealth first, then the stealth set's Sprint and Cheap Shot, the Sap on a creature that would join
    // (KC.209), the openers at high energy, Sprint on the approach, the openers by position
    FormRows, StealthMoveRows, spec::Opener("sap"), spec::Opener("garrote").When(spec::PowerAtLeast(60)),
    spec::Opener("ambush"), SprintRow, PositionalOpenerRows,
    // Flight (awareness AS12b): the move tools, the racials, the hold rows (Blind, Gouge: KC.203), the hinders
    FleeMoveRows, race::RaceRows, HoldRows, FleeHinderRows,
    // Rotation: the relieve stun first
    // The points held on a target that dies before the next point (KC.201), above Slice and Dice: a dying target
    // takes none
    ReliefRow, TricksRow, TricksDpsRow,
    spec::Spender("eviscerate").When(spec::Trigger("target dies before next point")), SliceRows, FlurryAoeRow,
    race::RaceCooldownRows, FlurryBoostRow, spec::Spender("riposte").When(spec::Trigger("riposte")),
    // Expose Armor grouped at five points (KC.204): the action's 25 s life gate keeps it to a durable target, the
    // exclusive rule (KC.21) off a target with an armor debuff at least as strong
    spec::Renewal("expose armor", Subject::Target).When(spec::Grouped(), spec::Combo(5)), RushRow,
    // Killing Spree beside Adrenaline Rush (KC16f review): the big cooldown rule holds it due only while the target
    // outlasts the burst, in a group the fight's first seconds, when the builder below it still had the energy
    spec::Cooldown("killing spree", spec::CooldownUse::Damage),
    // Rupture at five combo points, Eviscerate as its link
    spec::Spender("rupture").When(spec::Combo(5), spec::Trigger("target lives for rupture")),
    spec::Spender("eviscerate").When(spec::Combo(5)), KnivesRow,
    // Sinister Strike waits for high energy only while Fan of Knives can be due (its energy, 50), and in stealth, so
    // that an opener short of energy is not spoiled
    spec::Builder("sinister strike").When(spec::PowerAtLeast(60)),
    spec::Builder("sinister strike").When(spec::Trigger("knives not due"), spec::Lacks("stealth")),
    // Filler
    FillerRows);

inline constexpr spec::Table CombatTable{"combat", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                         CombatRows};
}  // namespace rogue

#endif
