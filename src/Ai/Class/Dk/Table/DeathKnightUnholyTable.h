/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTUNHOLYTABLE_H
#define PLAYERBOTS_DEATHKNIGHTUNHOLYTABLE_H

#include "DeathKnightRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Unholy death knight's combat (combat-foundation CFK8), one table at every level: rows in band order, the
// rotation in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays. Death
// and Decay is cast whenever it is ready; most rune rows wait while it is 2 s or less from ready, saving its runes

namespace deathknight
{
inline constexpr auto UnholyRows = spec::Rows(
    // Survive: Anti-Magic Zone, an unholy talent, after the shared rows
    SurviveHeadRows, RuneTapRow, spec::Defensive("anti-magic zone", HealthTier::Low),
    // Interrupt
    InterruptRows,
    // Move: Blood Presence
    spec::Form("blood presence"),
    // Flight (awareness AS12b): the move tools, the class's and the race's freeing tools, the hinders
    FreeRows, race::RaceRows, FleeHinderRows,
    // Rotation, at its head: the ghoul raised when missing, its stance and spells set (INTERFACE 15.6)
    spec::Pet("raise dead").Instead("no pet"), spec::Pet("toggle pet spell").Instead("has pet"),
    spec::Pet("set pet stance").Instead("new pet"), spec::Pet("toggle pet spell").Instead("new pet"),
    // Rotation
    AoeHeadRows, race::RaceCooldownRows,
    // the runic power Arcane Torrent: the mana and energy forms share its name and keep the racials strategy
    // (CF.218)
    spec::Cooldown("arcane torrent", spec::CooldownUse::Damage),
    spec::Cooldown("army of the dead", spec::CooldownUse::Damage),
    spec::Cooldown("death and decay", spec::CooldownUse::Damage), spec::Renewal("bone shield", Subject::Self),
    spec::Renewal("icy touch", Subject::TargetMine)
        .Instead("icy touch 3s")
        .When(spec::Trigger("death and decay cooldown")),
    EmpowerRow,
    spec::Renewal("plague strike", Subject::TargetMine)
        .Instead("plague strike 3s")
        .When(spec::Trigger("death and decay cooldown")),
    PestilenceAoeRow, BloodBoilAoeRow, spec::Builder("icy touch").When(spec::Trigger("high frost rune")),
    spec::Aoe("corpse explosion", spec::Centre::Target, 3).Option("unholy aoe"),
    spec::Builder("blood strike").When(spec::Trigger("high blood rune")), HornRows,
    spec::Builder("plague strike").When(spec::Trigger("high unholy rune")),
    spec::Spender("corpse explosion").Instead("loot available").Option("unholy aoe"),
    // the rune spenders while Death and Decay is more than 2 s from ready, Ghoul Frenzy first (the old node's order)
    spec::Pet("ghoul frenzy").Instead("death and decay cooldown"),
    spec::Builder("scourge strike").When(spec::Trigger("death and decay cooldown")),
    spec::Builder("blood strike").When(spec::Trigger("death and decay cooldown"), spec::Trigger("no desolation")),
    spec::Builder("icy touch").When(spec::Trigger("death and decay cooldown")),
    spec::Builder("blood strike").When(spec::Trigger("death and decay cooldown")),
    spec::Builder("plague strike").When(spec::Trigger("death and decay cooldown")),
    // the old defaults
    spec::Cooldown("summon gargoyle", spec::CooldownUse::Damage), spec::Builder("horn of winter"),
    spec::Spender("death coil"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table UnholyTable{"unholy", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                         UnholyRows};
}  // namespace deathknight

#endif
