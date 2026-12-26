/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARLOCKDESTRUCTIONTABLE_H
#define PLAYERBOTS_WARLOCKDESTRUCTIONTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarlockRows.h"

// The Destruction warlock's combat (combat-foundation CFK10), one table at every level: rows in band order, the
// rotation in the old list's order; a spell not learned yet stands unknown and the next row plays. The role's flee
// answers an enemy too close

namespace warlock
{
inline constexpr auto DestructionRows = spec::Rows(
    // Survive, Dispel, Interrupt
    SurviveRows, FelhunterRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools, the racials, Drain Life (KC.31), the hinders
    race::RaceRows, DrainLifeLowRow, HealthFunnelRow, FleeHinderRows,
    // Rotation
    PetRows, DuelRows, TapRow, ShardRows, CcRows, GlyphTapRow, WardRow, TankRows, ImmolationAuraRow, AoeRows,
    race::RaceCooldownRows, spec::Renewal("immolate", Subject::TargetMine),
    // Conflagrate and Chaos Bolt whenever they are ready (their old nodes named no trigger; Conflagrate needs its
    // Immolate on the target, the spell's own state), Soul Fire on Decimation with time left (KC.40; the cast needs no
    // shard then, WarlockShards::SoulFireAllows), then the curse and the attackers' Agony (KC.36, KC.37)
    spec::Spender("conflagrate"), spec::Spender("chaos bolt"),
    spec::Proc("soul fire", "decimation", spec::Subject::Target).Instead("decimation"), CurseFamily, AgonyOnAttackerRow,
    // Shadowburn on a dying target, Drain Soul after it and only for a shard (KC.40)
    spec::Spender("shadowburn").When(spec::Trigger("target critical health")),
    spec::Spender("drain soul").When(spec::Trigger("target critical health")),
    // the old defaults, the corruption renewals among them at their old place
    spec::Spender("immolate"), spec::Spender("incinerate"),
    spec::Renewal("corruption on attacker", Subject::Attacker).Effect("corruption"),
    spec::Renewal("corruption", Subject::TargetMine).When(spec::TargetLacks("seed of corruption", spec::Mine)),
    spec::Spender("corruption"), spec::Spender("shadow bolt"),
    // Filler
    FillerRows);

inline constexpr spec::Table DestructionTable{"destro", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                              DestructionRows};
}  // namespace warlock

#endif
