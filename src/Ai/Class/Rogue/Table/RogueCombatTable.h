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
    // Move: Stealth first, then the stealth set's Sprint and Cheap Shot, the openers at high energy, Sprint on the
    // approach, the openers by position
    FormRows, StealthMoveRows, spec::Opener("garrote").When(spec::PowerAtLeast(60)), spec::Opener("ambush"), SprintRow,
    PositionalOpenerRows,
    // Flight (awareness AS12b): the move tools, the racials, the hold rows (Blind, Gouge: KC.203), the hinders
    FleeMoveRows, race::RaceRows, HoldRows, FleeHinderRows,
    // Rotation: the relieve stun first
    ReliefRow, TricksRow, spec::Renewal("slice and dice", Subject::Self), FlurryAoeRow, race::RaceCooldownRows,
    FlurryBoostRow, spec::Spender("riposte").When(spec::Trigger("riposte")),
    spec::Renewal("expose armor", Subject::Target).Instead("expose armor"), RushRow,
    spec::Spender("eviscerate").When(spec::Trigger("target with combo points almost dead")),
    // Rupture at five combo points, Eviscerate as its link
    spec::Spender("rupture").When(spec::Combo(5)), spec::Spender("eviscerate").When(spec::Combo(5)), KnivesRow,
    spec::Builder("sinister strike").When(spec::PowerAtLeast(60)),
    // the old default
    spec::Cooldown("killing spree", spec::CooldownUse::Damage),
    // Filler
    FillerRows);

inline constexpr spec::Table CombatTable{"combat", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                         CombatRows};
}  // namespace rogue

#endif
