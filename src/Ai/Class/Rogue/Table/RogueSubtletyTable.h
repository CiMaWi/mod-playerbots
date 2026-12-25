/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUESUBTLETYTABLE_H
#define PLAYERBOTS_ROGUESUBTLETYTABLE_H

#include "RogueRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Subtlety rogue's combat (class-combat KC16e-2, KC.206), one table at every level: rows in band order; a spell
// not learned yet stands unknown and the next row plays. Energy and combo points by the atoms (INTERFACE 15.5). The
// factory gives the Subtlety tab this table from KC29 on; until then a case sets it by hand

namespace rogue
{
inline constexpr auto SubtletyRows = spec::Rows(
    // Survive, Interrupt
    SurviveRows, InterruptRows,
    // Move: Stealth first, then the stealth set's Sprint and Cheap Shot, Shadowstep onto the target (30 s) before
    // Sprint (3 min), the openers: the Sap on a creature that would join (KC.209), Premeditation's points, then
    // Ambush and Garrote (their own weapon and position gates), Sprint on the approach, the openers by position
    FormRows, StealthMoveRows, spec::MoveTool("shadowstep", spec::Purpose::Close), spec::Opener("sap"),
    spec::Opener("premeditation"), spec::Opener("ambush"), spec::Opener("garrote"), SprintRow, PositionalOpenerRows,
    // Flight (awareness AS12b): the move tools, the racials, the hold rows (Blind, Gouge: KC.203), the hinders
    FleeMoveRows, race::RaceRows, HoldRows, FleeHinderRows,
    // Rotation: the relieve stun first
    ReliefRow, TricksRow, TricksDpsRow,
    // Shadow Dance (KC.207): the stealth abilities under the dance's aura, which gives no stealth aura, so they are
    // Rotation rows stated on it (Premeditation with no points held, Ambush by its own weapon and position gates); the
    // dance itself once the energy for them is prepared and only from behind the target, where Ambush can follow
    spec::Builder("premeditation").When(spec::Has("shadow dance")),
    spec::Builder("ambush").When(spec::Has("shadow dance")),
    spec::Cooldown("shadow dance", spec::CooldownUse::Damage)
        .When(spec::PowerAtLeast(80), spec::Trigger("behind target")),
    // The points held on a target that dies before the next point (KC.201), above Slice and Dice: a dying target
    // takes none
    spec::Spender("eviscerate").When(spec::Trigger("target dies before next point")), SliceRows,
    // Preparation resets the escapes while one of them cools (its action's gate)
    spec::Cooldown("preparation", spec::CooldownUse::Reset), race::RaceCooldownRows,
    // Rupture at five combo points (on a creature only with 12 s of life left), Eviscerate as its link
    spec::Spender("rupture").When(spec::Combo(5), spec::Trigger("target lives for rupture")),
    spec::Spender("eviscerate").When(spec::Combo(5)), KnivesRow,
    // Backstab behind the target (its own dagger gate), Hemorrhage there only at high energy, which Backstab needs, and
    // at any energy when not behind and out of stealth, Sinister Strike only before Hemorrhage is known
    spec::Builder("backstab").When(spec::Trigger("behind target")),
    spec::Builder("hemorrhage").When(spec::PowerAtLeast(60)),
    spec::Builder("hemorrhage").When(spec::Trigger("not behind target"), spec::Lacks("stealth")),
    spec::Builder("sinister strike").Requires(spec::NotKnows("hemorrhage")),
    // Filler
    FillerRows);

inline constexpr spec::Table SubtletyTable{"subtlety", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                           SubtletyRows};
}  // namespace rogue

#endif
