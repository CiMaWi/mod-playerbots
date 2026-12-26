/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEFIRETABLE_H
#define PLAYERBOTS_MAGEFIRETABLE_H

#include "MageRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Fire mage's combat (combat-foundation CFK9), one table at every level: rows in band order, the rotation in the
// old list's order; a spell not learned yet stands unknown and the next row plays. The Fire tab plays this table
// until the factory picks frostfire (mage::PlaysFrostfire). The role's flee answers the dead zone below Blink; under
// "firestarter" the bot walks into melee instead

namespace mage
{
inline constexpr auto FireRows = spec::Rows(
    // Survive, Dispel, Interrupt, Move
    SurviveRows, CureRows, StealRow, InterruptRows, HoldFirstRows, NovaRow, FireMoveRows, ConeRow, BlinkRow,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeMoveRows, race::RaceRows,
    // Rotation
    WardRows, ManaRows, FireAoeRows, CcRow, HotStreakRow, AoeRows, BombAttackersRow, ArmorRows, FireDebuffRows,
    // option "boost": Combustion, Mirror Image
    race::RaceCooldownRows, spec::Cooldown("combustion", spec::CooldownUse::Damage).Option("boost"),
    spec::Cooldown("mirror image", spec::CooldownUse::Damage).Option("boost"),
    // Against a player the short cast (class matchups VM10)
    spec::Spender("scorch").When(spec::TargetIsPlayer()),
    // the old defaults: Frostbolt on a target immune to fire, Fire Blast while moving
    spec::Spender("fireball"), spec::Spender("frostbolt"), spec::Spender("fire blast"),
    // Filler
    FillerRows);

inline constexpr spec::Table FireTable{"fire", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED, FireRows,
                                       Firestarter};
}  // namespace mage

#endif
