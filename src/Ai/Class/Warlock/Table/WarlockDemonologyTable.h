/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARLOCKDEMONOLOGYTABLE_H
#define PLAYERBOTS_WARLOCKDEMONOLOGYTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarlockRows.h"

// The Demonology warlock's combat (combat-foundation CFK10), one table at every level (every warlock below level 10
// plays it): rows in band order, the rotation in the old list's order; a spell not learned yet stands unknown and the
// next row plays. The flee answers an enemy too close only out of Metamorphosis; the table's state walks into melee
// while Immolation Aura is up in a group (a solo warlock stays a caster, KC.38)

namespace warlock
{
// The flee: an enemy too close while Metamorphosis is not active (INTERFACE 15.14)
inline constexpr std::string_view MetaFleeTrigger = "meta melee flee check";

inline constexpr auto DemonologyRows = spec::Rows(
    // Survive, Dispel, Interrupt
    SurviveRows, FelhunterRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools, the racials, Drain Life (KC.31), the hinders
    race::RaceRows, DrainLifeLowRow, HealthFunnelRow, FleeHinderRows,
    // Rotation: a lost pet under Fel Domination, Demonic Empowerment on the pet, then the mana and shard upkeep
    PetRows, DuelRows, spec::Renewal("demonic empowerment", Subject::Pet), TapRow, ShardRows, CcRows, GlyphTapRow,
    race::RaceCooldownRows, spec::Cooldown("metamorphosis", spec::CooldownUse::Damage), WardRow, TankRows,
    ImmolationAuraRow,
    // Shadow Cleave, Metamorphosis' area strike, on the target and one more enemy beside it (KC.39)
    spec::Aoe("shadow cleave", spec::Centre::Target, 2).When(spec::Has("metamorphosis")).Option("aoe"),
    // Demon Charge while Immolation Aura is up, in a group only (KC.38)
    spec::Cooldown("demon charge", spec::CooldownUse::Move).When(spec::Has("immolation aura"), spec::Grouped()),
    AoeRows,
    // The target's own damage over time and the curse, then the attackers' (KC.37)
    spec::Renewal("corruption", Subject::TargetMine).When(spec::TargetLacks("seed of corruption", spec::Mine)),
    spec::Renewal("immolate", Subject::TargetMine), CurseFamily,
    spec::Renewal("corruption on attacker", Subject::Attacker).Effect("corruption"),
    spec::Renewal("immolate on attacker", Subject::Attacker), AgonyOnAttackerRow,
    spec::Spender("drain soul").When(spec::Trigger("target critical health")),
    // Soul Fire on Decimation with time left, Incinerate on Molten Core
    spec::Proc("soul fire", "decimation", spec::Subject::Target).Instead("decimation"),
    spec::Proc("incinerate", "molten core", spec::Subject::Target),
    // the old defaults
    spec::Spender("corruption"), spec::Spender("immolate"), spec::Spender("shadow bolt"), spec::Spender("incinerate"),
    // Filler
    FillerRows);

inline constexpr spec::Table DemonologyTable{
    "demo", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED, DemonologyRows, MetaMelee, MetaFleeTrigger};
}  // namespace warlock

#endif
