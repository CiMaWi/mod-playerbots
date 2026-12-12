/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUEASSASSINATIONTABLE_H
#define PLAYERBOTS_ROGUEASSASSINATIONTABLE_H

#include "RogueRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Assassination rogue's combat (combat-foundation CFK11), one table at every level, played by the Subtlety tab
// too (INTERFACE 15.2): rows in band order, the rotation in the old list's order; a spell not learned yet stands
// unknown and the next row plays. Energy and combo points by the atoms (INTERFACE 15.5)

namespace rogue
{
inline constexpr auto AssassinationRows = spec::Rows(
    // Survive, Interrupt
    SurviveRows, InterruptRows,
    // Move: Stealth first, then the stealth set's Sprint and Cheap Shot, the openers at high energy, Sprint on the
    // approach, the openers by position
    FormRows, StealthMoveRows, spec::Opener("garrote").When(spec::PowerAtLeast(60)),
    spec::Opener("ambush").When(spec::PowerAtLeast(60)), SprintRow, PositionalOpenerRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeMoveRows, race::RaceRows, FleeHinderRows,
    // Rotation
    SapRow, TricksRow, spec::Renewal("hunger for blood", Subject::Self),
    spec::Cooldown("cold blood").When(spec::Combo(4)), spec::Renewal("slice and dice", Subject::Self),
    // Envenom at four combo points, Eviscerate as its link
    spec::Spender("envenom").When(spec::Combo(4)), spec::Spender("eviscerate").When(spec::Combo(4)), FlurryAoeRow,
    spec::Spender("envenom").When(spec::Trigger("target with combo points almost dead")),
    spec::Spender("eviscerate").When(spec::Trigger("target with combo points almost dead")), FlurryBoostRow,
    spec::Renewal("expose armor", Subject::Target).Instead("expose armor"), RushRow, KnivesRow,
    // Mutilate at high energy, Backstab and Sinister Strike as its links
    spec::Builder("mutilate").When(spec::PowerAtLeast(60)), spec::Builder("backstab").When(spec::PowerAtLeast(60)),
    spec::Builder("sinister strike").When(spec::PowerAtLeast(60)),
    // Filler
    FillerRows);

inline constexpr spec::Table AssassinationTable{"assassin", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                                AssassinationRows};
}  // namespace rogue

#endif
