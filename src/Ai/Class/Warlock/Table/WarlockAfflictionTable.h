/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARLOCKAFFLICTIONTABLE_H
#define PLAYERBOTS_WARLOCKAFFLICTIONTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarlockRows.h"

// The Affliction warlock's combat (combat-foundation CFK10), one table at every level: rows in band order, the
// rotation in the old list's order; a spell not learned yet stands unknown and the next row plays. The role's flee
// answers an enemy too close

namespace warlock
{
inline constexpr auto AfflictionRows = spec::Rows(
    // Survive, Dispel, Interrupt
    SurviveRows, FelhunterRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools, the racials, Drain Life (KC.31), the hinders
    race::RaceRows, DrainLifeRow, HealthFunnelRow, FleeHinderRows,
    // Rotation
    PetRows, DuelRows, TapRow, DarkPactRow, ShardRows, CcRows, GlyphTapRow, WardRow, TankRows, ImmolationAuraRow,
    AoeRows, race::RaceCooldownRows,
    // The target's own damage over time, the curse and Haunt, then the attackers' (KC.37). Immolate only while the
    // bot's own Unstable Affliction is not on the target: the core keeps the two apart per caster (spell_group 1099),
    // so Immolate plays until Unstable Affliction is known
    spec::Renewal("corruption", Subject::TargetMine).When(spec::TargetLacks("seed of corruption", spec::Mine)),
    spec::Renewal("unstable affliction", Subject::TargetMine),
    spec::Renewal("immolate", Subject::TargetMine).When(spec::TargetLacks("unstable affliction", spec::Mine)),
    CurseFamily, spec::Renewal("haunt", Subject::TargetMine),
    spec::Renewal("corruption on attacker", Subject::Attacker).Effect("corruption"),
    spec::Renewal("unstable affliction on attacker", Subject::Attacker), AgonyOnAttackerRow,
    // Shadow Bolt on a Shadow Trance (Nightfall), Drain Soul on a dying target
    spec::Proc("shadow bolt", "shadow trance", spec::Subject::Target),
    spec::Spender("drain soul").When(spec::Trigger("target critical health")),
    // the old defaults
    spec::Spender("corruption"), spec::Spender("unstable affliction"), spec::Spender("haunt"),
    spec::Spender("shadow bolt"),
    // Filler
    FillerRows);

inline constexpr spec::Table AfflictionTable{"affli", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                             AfflictionRows};
}  // namespace warlock

#endif
