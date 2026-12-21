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
    FormRows, StealthMoveRows, spec::Opener("garrote").When(spec::PowerAtLeast(60)), spec::Opener("ambush"), SprintRow,
    PositionalOpenerRows,
    // Flight (awareness AS12b): the move tools, the racials, the hold rows (Blind, Gouge: KC.203), the hinders
    FleeMoveRows, race::RaceRows, HoldRows, FleeHinderRows,
    // Rotation: the relieve stun first
    ReliefRow, TricksRow, spec::Renewal("hunger for blood", Subject::Self), race::RaceCooldownRows,
    spec::Cooldown("cold blood", spec::CooldownUse::Damage).When(spec::Combo(4)),
    // The points held on a target that dies before the next point (KC.201), above Slice and Dice: a dying target
    // takes none
    spec::Spender("envenom").When(spec::Trigger("target dies before next point")),
    spec::Spender("eviscerate").When(spec::Trigger("target dies before next point")),
    spec::Renewal("slice and dice", Subject::Self),
    // Envenom at four combo points, Eviscerate as its link; no Expose Armor (KC.204: the points are Envenom's)
    spec::Spender("envenom").When(spec::Combo(4)), spec::Spender("eviscerate").When(spec::Combo(4)), FlurryAoeRow,
    FlurryBoostRow, RushRow, KnivesRow,
    // Mutilate and Backstab when the bot can pay (the cast gate), Sinister Strike at high energy as their link
    spec::Builder("mutilate"), spec::Builder("backstab"), spec::Builder("sinister strike").When(spec::PowerAtLeast(60)),
    // Filler
    FillerRows);

inline constexpr spec::Table AssassinationTable{"assassin", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                                AssassinationRows};
}  // namespace rogue

#endif
